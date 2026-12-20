#include "audio_engine.h"
#include "board_pins.h"
#include "config_store.h"
#include <driver/i2s_std.h>
#include <LittleFS.h>
#include <SD.h>
#include <math.h>
#include "es8311.h"

static i2s_chan_handle_t s_txChan = nullptr;
static i2s_chan_handle_t s_rxChan = nullptr;
static es8311_handle_t   s_esHandle = nullptr;
static TaskHandle_t      s_audioTask = nullptr;

enum PlaySourceType : uint8_t {
  SRC_NONE = 0,
  SRC_FILE_LFS,
  SRC_FILE_SD,
  SRC_MEM_WAV,
  SRC_TEST_TONE,
  SRC_SFX
};

static int16_t* s_sfxBuf = nullptr;
#define SFX_MAX_SAMPLES (AUDIO_SAMPLE_RATE * 7 / 10)

struct PlayRequest {
  PlaySourceType type;
  char path[128];
  uint8_t sfx;
  const uint8_t* memPtr;
  size_t memLen;
};

static QueueHandle_t s_playQueue = nullptr;
static volatile bool s_playing = false;
static volatile bool s_stopRequested = false;
static volatile bool s_recording = false;
static volatile bool s_otaPaused = false;
static volatile bool s_noiseTriggered = false;
static volatile float s_mouthLevel = 0.0f;
static volatile float s_micLevel = 0.0f;
static volatile uint32_t s_lastPlayEndMs = 0;

// Hold-to-Talk PSRAM recording buffer (192 KB)
static int16_t* s_recBuf = nullptr;
static volatile uint32_t s_recSamples = 0;
static uint8_t s_micBars[32] = {0};
static uint8_t s_barIdx = 0;

// Standard IMA-ADPCM tables
static const int8_t kImaIndexTable[16] = {
  -1, -1, -1, -1, 2, 4, 6, 8,
  -1, -1, -1, -1, 2, 4, 6, 8
};
static const int16_t kImaStepTable[89] = {
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
  19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
  50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
  130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
  337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
  876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
  2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
  5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
  15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static inline int16_t imaDecodeNibble(uint8_t nibble, int32_t& predictor, int& stepIdx) {
  int step = kImaStepTable[stepIdx];
  int diff = step >> 3;
  if (nibble & 1) diff += step >> 2;
  if (nibble & 2) diff += step >> 1;
  if (nibble & 4) diff += step;
  if (nibble & 8) predictor -= diff;
  else            predictor += diff;
  if (predictor > 32767) predictor = 32767;
  if (predictor < -32768) predictor = -32768;
  stepIdx += kImaIndexTable[nibble & 0x0F];
  if (stepIdx < 0) stepIdx = 0;
  if (stepIdx > 88) stepIdx = 88;
  return (int16_t)predictor;
}

// Output mono 16-bit PCM @ 16kHz to 32-bit stereo I2S TX + update real-time lip-sync RMS
static void writePcmChunkAndLipSync(const int16_t* mono, size_t count) {
  static int32_t s_i2sOut[512]; // 256 stereo frames
  size_t pos = 0;
  while (pos < count && !s_stopRequested) {
    size_t n = min((size_t)256, count - pos);
    uint64_t sumSq = 0;
    for (size_t i = 0; i < n; i++) {
      int16_t s = mono[pos + i];
      sumSq += (int64_t)s * (int64_t)s;
      int32_t s32 = ((int32_t)s) << 16;
      s_i2sOut[i * 2]     = s32;
      s_i2sOut[i * 2 + 1] = s32;
    }
    float rms = sqrtf((float)sumSq / (float)n) / 11500.0f;
    if (rms > 1.0f) rms = 1.0f;
    // Fast attack, smooth release for expressive lip-sync
    float cur = s_mouthLevel;
    s_mouthLevel = (rms > cur) ? (cur * 0.25f + rms * 0.75f) : (cur * 0.65f + rms * 0.35f);

    size_t written = 0;
    i2s_channel_write(s_txChan, s_i2sOut, n * 2 * sizeof(int32_t), &written, pdMS_TO_TICKS(100));
    pos += n;
  }
}

static void writeSilenceFrames(size_t frames) {
  int32_t zeros[128] = {0};
  size_t done = 0;
  while (done < frames) {
    size_t n = min((size_t)64, frames - done);
    size_t written = 0;
    i2s_channel_write(s_txChan, zeros, n * 2 * sizeof(int32_t), &written, pdMS_TO_TICKS(50));
    done += n;
  }
  s_mouthLevel = 0.0f;
}

// Abstract byte reader over File (LFS or SD) or Memory buffer
struct WavReader {
  File file;
  bool isSD = false;
  const uint8_t* mem = nullptr;
  size_t memLen = 0;
  size_t memPos = 0;

  size_t read(uint8_t* dst, size_t len) {
    if (mem) {
      if (memPos >= memLen) return 0;
      size_t n = min(len, memLen - memPos);
      memcpy(dst, mem + memPos, n);
      memPos += n;
      return n;
    }
    if (isSD && g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
    size_t n = file.read(dst, len);
    if (isSD && g_spiMutex) xSemaphoreGive(g_spiMutex);
    return n;
  }

  bool skip(size_t len) {
    if (mem) {
      memPos = min(memLen, memPos + len);
      return true;
    }
    if (isSD && g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
    bool ok = file.seek(file.position() + len);
    if (isSD && g_spiMutex) xSemaphoreGive(g_spiMutex);
    return ok;
  }

  void close() {
    if (!mem && file) {
      if (isSD && g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
      file.close();
      if (isSD && g_spiMutex) xSemaphoreGive(g_spiMutex);
    }
  }
};

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t* p) { return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24)); }

static void playWavStream(WavReader& r) {
  uint8_t hdr[12];
  if (r.read(hdr, 12) != 12) return;
  if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) return;

  uint16_t fmtTag = 0, channels = 1, blockAlign = 0, bitsPerSample = 16;
  uint32_t sampleRate = 16000, dataSize = 0;
  bool foundFmt = false, foundData = false;

  while (!foundData) {
    uint8_t chdr[8];
    if (r.read(chdr, 8) != 8) break;
    uint32_t csz = rd32(chdr + 4);
    if (memcmp(chdr, "fmt ", 4) == 0) {
      uint8_t fmt[24] = {0};
      size_t toRead = min((size_t)csz, sizeof(fmt));
      if (r.read(fmt, toRead) != toRead) break;
      if (csz > toRead) r.skip(csz - toRead);
      fmtTag        = rd16(fmt + 0);
      channels      = rd16(fmt + 2);
      sampleRate    = rd32(fmt + 4);
      blockAlign    = rd16(fmt + 12);
      bitsPerSample = rd16(fmt + 14);
      foundFmt = true;
    } else if (memcmp(chdr, "data", 4) == 0) {
      dataSize = csz;
      foundData = true;
    } else {
      r.skip(csz + (csz & 1));
    }
  }

  // Streamed WAVs may carry a placeholder/zero data size: use what is actually in memory
  if (r.mem && foundData && (dataSize == 0xFFFFFFFF || dataSize == 0)) {
    dataSize = (r.memLen > r.memPos) ? (uint32_t)(r.memLen - r.memPos) : 0;
  }
  if (r.mem && foundData && dataSize > r.memLen - r.memPos) {
    dataSize = (uint32_t)(r.memLen - r.memPos);
  }

  if (!foundFmt || !foundData || dataSize == 0) return;

  if (fmtTag == 0x0011 && channels == 1 && blockAlign >= 8 && blockAlign <= 1024) {
    // Microsoft IMA-ADPCM mono WAV (16 kHz)
    static uint8_t blockBuf[1024];
    static int16_t decBuf[2048];
    size_t remaining = dataSize;
    while (remaining >= 4 && !s_stopRequested) {
      size_t chunk = min((size_t)blockAlign, remaining);
      size_t got = r.read(blockBuf, chunk);
      if (got < 4) break;
      remaining -= got;

      int32_t pred = (int16_t)rd16(blockBuf);
      int stepIdx  = blockBuf[2];
      if (stepIdx > 88) stepIdx = 88;
      size_t outN = 0;
      decBuf[outN++] = (int16_t)pred;
      for (size_t i = 4; i < got && outN + 2 <= 2048; i++) {
        uint8_t b = blockBuf[i];
        decBuf[outN++] = imaDecodeNibble(b & 0x0F, pred, stepIdx);
        decBuf[outN++] = imaDecodeNibble((b >> 4) & 0x0F, pred, stepIdx);
      }
      writePcmChunkAndLipSync(decBuf, outN);
    }
  } else if (fmtTag == 0x0001 && bitsPerSample == 16 && (channels == 1 || channels == 2)) {
    // Uncompressed 16-bit PCM WAV with on-the-fly resampling to 16 kHz if needed
    static uint8_t rawBuf[2048];
    static int16_t monoIn[1024];
    static int16_t resampOut[1024];
    size_t remaining = dataSize;
    float ratio = (float)sampleRate / (float)AUDIO_SAMPLE_RATE;
    // Source-sample position of the next output sample, relative to the current chunk.
    // Starts at 0 so the very first output is the first real sample (no leading zero).
    double fracPos = 0.0;
    int16_t prevSample = 0;
    bool havePrev = false;

    while (remaining > 0 && !s_stopRequested) {
      size_t want = min(sizeof(rawBuf), remaining);
      want -= (want % (channels * 2));
      if (want == 0) break;
      size_t got = r.read(rawBuf, want);
      if (got < (size_t)(channels * 2)) break;
      remaining -= got;

      size_t frames = got / (channels * 2);
      const int16_t* s16 = (const int16_t*)rawBuf;
      for (size_t i = 0; i < frames; i++) {
        if (channels == 1) monoIn[i] = s16[i];
        else monoIn[i] = (int16_t)(((int32_t)s16[i * 2] + (int32_t)s16[i * 2 + 1]) >> 1);
      }

      if (sampleRate == AUDIO_SAMPLE_RATE) {
        writePcmChunkAndLipSync(monoIn, frames);
      } else {
        size_t outN = 0;
        while (fracPos < (double)frames && outN < 1024) {
          int idx = (int)fracPos;
          float t = (float)(fracPos - idx);
          int16_t b = monoIn[idx];
          int16_t a = (idx == 0) ? (havePrev ? prevSample : b) : monoIn[idx - 1];
          resampOut[outN++] = (int16_t)(a + (b - a) * t);
          fracPos += ratio;
        }
        fracPos -= (double)frames;
        prevSample = monoIn[frames - 1];
        havePrev = true;
        if (outN > 0) writePcmChunkAndLipSync(resampOut, outN);
      }
    }
  }
}

static void playAngryTestTone() {
  static int16_t buf[256];
  // Punchy 0.45s angry two-tone buzzer/growl for speaker check
  for (int seg = 0; seg < 2 && !s_stopRequested; seg++) {
    float freq = (seg == 0) ? 220.0f : 165.0f;
    float phase = 0.0f;
    for (int c = 0; c < 14 && !s_stopRequested; c++) {
      for (int i = 0; i < 256; i++) {
        float env = (c < 12) ? 0.75f : (1.0f - (float)(c - 12) / 2.0f) * 0.75f;
        float v = sinf(phase) * 0.7f + sinf(phase * 2.0f) * 0.25f + sinf(phase * 3.0f) * 0.15f;
        buf[i] = (int16_t)(v * env * 22000.0f);
        phase += 2.0f * (float)M_PI * freq / (float)AUDIO_SAMPLE_RATE;
        if (phase > 6.283185f) phase -= 6.283185f;
      }
      writePcmChunkAndLipSync(buf, 256);
    }
  }
}


// ---------------------------------------------------------------------------
// v1.3 synthesized prank SFX (no ElevenLabs credits, no LittleFS files)
// ---------------------------------------------------------------------------
static inline float sfxNoise() {
  return (float)random(-10000, 10001) / 10000.0f;
}
static inline float sfxSaw(float ph) {  // ph in radians
  float x = ph / (2.0f * (float)M_PI);
  x -= floorf(x);
  return 2.0f * x - 1.0f;
}
static inline float sfxClip(float v) {
  // soft saturation for loudness without harsh digital clipping
  return tanhf(v * 1.3f) / tanhf(1.3f);
}

static size_t synthSfx(SfxType type, int16_t* out) {
  const float sr = (float)AUDIO_SAMPLE_RATE;
  float dur = 0.5f;
  switch (type) {
    case SFX_WATER:  dur = 0.55f; break;
    case SFX_HORN:   dur = 0.60f; break;
    case SFX_WRENCH: dur = 0.45f; break;
    case SFX_SPLAT:  dur = 0.38f; break;
    case SFX_CAP:        dur = 0.28f; break;
    case SFX_UNPLUG:     dur = 0.42f; break;
    case SFX_PLUG_IN:    dur = 0.36f; break;
    case SFX_LOW_BATT:   dur = 0.44f; break;
    case SFX_SPARK_HIT:  dur = 0.14f; break;
    case SFX_SPARK_MISS: dur = 0.22f; break;
    case SFX_CARD_DEAL:  dur = 0.10f; break;
    case SFX_WIN:        dur = 0.42f; break;
    case SFX_BUST:       dur = 0.45f; break;
    case SFX_BELL:       dur = 0.62f; break;
    default: break;
  }
  size_t n = (size_t)(dur * sr);
  if (n > SFX_MAX_SAMPLES) n = SFX_MAX_SAMPLES;

  float lp = 0.0f, hp = 0.0f, prevN = 0.0f;
  float ph1 = 0.0f, ph2 = 0.0f, ph3 = 0.0f;
  float thudPh = 0.0f;

  for (size_t i = 0; i < n; i++) {
    float t = (float)i / sr;
    float u = (float)i / (float)n;   // 0..1 progress
    float v = 0.0f;
    float nz = sfxNoise();

    switch (type) {
      case SFX_WATER: {
        // pressurized spray: band-passed noise with flutter, fading out
        lp += 0.55f * (nz - lp);
        float band = lp - prevN * 0.3f;
        prevN = lp;
        float sprayEnv = (t < 0.03f) ? t / 0.03f : expf(-(t - 0.03f) * 3.2f);
        float flutter = 0.8f + 0.2f * sinf(2.0f * (float)M_PI * 23.0f * t);
        v = band * sprayEnv * flutter * 1.1f;
        // splash around 0.22s: lower, bubbly noise burst
        if (t > 0.20f) {
          float st = t - 0.20f;
          hp += 0.18f * (nz - hp);
          v += hp * expf(-st * 9.0f) * 1.4f;
        }
        // short electric zap crackle from 0.34s
        if (t > 0.34f) {
          float zt = t - 0.34f;
          float gate = (random(100) < 22) ? 1.0f : 0.15f;
          float zap = sfxSaw(2.0f * (float)M_PI * (1800.0f + 900.0f * sinf(zt * 140.0f)) * t) * 0.5f + nz * 0.5f;
          v += zap * gate * expf(-zt * 10.0f) * 0.9f;
        }
        break;
      }
      case SFX_HORN: {
        // classic dual-detuned brassy air horn: 370 Hz + 466 Hz + harmonics
        float bend = (t < 0.05f) ? (0.94f + 0.06f * t / 0.05f) : 1.0f;  // slight attack scoop
        float vib = 1.0f + 0.006f * sinf(2.0f * (float)M_PI * 6.0f * t);
        ph1 += 2.0f * (float)M_PI * 370.0f * bend * vib / sr;
        ph2 += 2.0f * (float)M_PI * 466.0f * bend * vib / sr;
        float a = sfxSaw(ph1) + 0.35f * sfxSaw(2.0f * ph1) + 0.15f * sfxSaw(3.0f * ph1);
        float b = sfxSaw(ph2) + 0.35f * sfxSaw(2.0f * ph2) + 0.15f * sfxSaw(3.0f * ph2);
        float env = (t < 0.02f) ? t / 0.02f : ((u > 0.88f) ? (1.0f - u) / 0.12f : 1.0f);
        float raw = (a + b) * 0.42f;
        lp += 0.45f * (raw - lp);  // brassy low-pass
        v = lp * env * 1.25f;
        break;
      }
      case SFX_WRENCH: {
        // metallic CLANG: inharmonic partials with exponential decay + strike click
        float dec1 = expf(-t * 7.0f), dec2 = expf(-t * 10.0f), dec3 = expf(-t * 15.0f);
        ph1 += 2.0f * (float)M_PI * 860.0f / sr;
        ph2 += 2.0f * (float)M_PI * 1340.0f / sr;
        ph3 += 2.0f * (float)M_PI * 2120.0f / sr;
        // FM shimmer on the upper partials
        float mod = 0.8f * sinf(2.0f * (float)M_PI * 317.0f * t) * expf(-t * 6.0f);
        v = 0.55f * sinf(ph1) * dec1 + 0.40f * sinf(ph2 + mod) * dec2 + 0.30f * sinf(ph3 + mod * 1.5f) * dec3;
        v += 0.22f * sinf(2.0f * (float)M_PI * 3170.0f * t) * expf(-t * 22.0f);
        if (t < 0.012f) v += nz * (1.0f - t / 0.012f) * 0.9f;
        break;
      }
      case SFX_SPLAT: {
        // wet low pitch-drop thud + filtered noise squelch
        float f = 70.0f + 190.0f * expf(-t * 14.0f);
        thudPh += 2.0f * (float)M_PI * f / sr;
        float thud = sinf(thudPh) * expf(-t * 9.0f);
        lp += 0.12f * (nz - lp);
        float squelchEnv = (t < 0.02f) ? t / 0.02f : expf(-(t - 0.02f) * 8.0f);
        float wob = 0.6f + 0.4f * sinf(2.0f * (float)M_PI * (35.0f - 50.0f * u) * t);
        v = thud * 1.0f + lp * squelchEnv * wob * 3.2f;
        if (t > 0.12f && random(100) < 3) v += nz * 0.5f * expf(-(t - 0.12f) * 6.0f); // bubble pops
        break;
      }
      case SFX_CAP: {
        // fast cartoon WHOOSH-SNAP: rising noise sweep then a sharp snap
        float cutoff = 0.05f + 0.6f * u;
        lp += cutoff * (nz - lp);
        if (t < 0.19f) {
          float env = sinf((float)M_PI * t / 0.19f);
          v = lp * env * 1.6f;
          // rising whistle
          ph1 += 2.0f * (float)M_PI * (400.0f + 2200.0f * t / 0.19f) / sr;
          v += sinf(ph1) * env * 0.25f;
        } else {
          float st = t - 0.19f;
          hp = nz - lp;
          v = hp * expf(-st * 60.0f) * 1.6f + sinf(2.0f * (float)M_PI * 1500.0f * st) * expf(-st * 45.0f) * 0.6f;
        }
        break;
      }
      case SFX_UNPLUG: {
        // descending power-down bzzt / electrical whine
        float f = 520.0f * expf(-t * 4.5f) + 65.0f;
        ph1 += 2.0f * (float)M_PI * f / sr;
        float buzz = sfxSaw(ph1) * 0.65f + nz * 0.35f * expf(-t * 6.0f);
        float env = (t < 0.015f) ? t / 0.015f : expf(-t * 2.8f);
        v = buzz * env * 1.15f;
        break;
      }
      case SFX_PLUG_IN: {
        // crisp rising 2-step power-up chime
        float f = (t < 0.14f) ? 440.0f : 660.0f;
        float lt = (t < 0.14f) ? t : (t - 0.14f);
        ph1 += 2.0f * (float)M_PI * f / sr;
        float env = (lt < 0.01f) ? lt / 0.01f : expf(-lt * 8.0f);
        v = (sinf(ph1) * 0.75f + sinf(ph1 * 2.0f) * 0.25f) * env * 1.1f;
        break;
      }
      case SFX_LOW_BATT: {
        // urgent double-beep warning
        bool on = (t < 0.14f) || (t >= 0.22f && t < 0.38f);
        if (on) {
          ph1 += 2.0f * (float)M_PI * 980.0f / sr;
          v = (sinf(ph1) * 0.7f + sfxSaw(ph1) * 0.25f) * 0.9f;
        }
        break;
      }
      case SFX_SPARK_HIT: {
        // snappy electric zap + high pop
        float f = 1400.0f + 900.0f * (1.0f - u);
        ph1 += 2.0f * (float)M_PI * f / sr;
        float env = expf(-t * 22.0f);
        v = (sinf(ph1) * 0.65f + nz * 0.45f) * env * 1.25f;
        break;
      }
      case SFX_SPARK_MISS: {
        // low harsh buzzer
        ph1 += 2.0f * (float)M_PI * 135.0f / sr;
        float env = (t < 0.01f) ? t / 0.01f : expf(-t * 8.0f);
        v = (sfxSaw(ph1) * 0.7f + sinf(ph1 * 1.5f) * 0.3f) * env * 1.05f;
        break;
      }
      case SFX_CARD_DEAL: {
        // crisp card snap/swish
        lp += 0.45f * (nz - lp);
        float env = (t < 0.008f) ? t / 0.008f : expf(-t * 36.0f);
        v = (nz - lp * 0.5f) * env * 1.3f;
        break;
      }
      case SFX_WIN: {
        // bright 3-note ascending chime (C5-E5-G5)
        float f = (t < 0.12f) ? 523.25f : ((t < 0.24f) ? 659.25f : 783.99f);
        float lt = (t < 0.12f) ? t : ((t < 0.24f) ? t - 0.12f : t - 0.24f);
        ph1 += 2.0f * (float)M_PI * f / sr;
        float env = (lt < 0.008f) ? lt / 0.008f : expf(-lt * 7.5f);
        v = (sinf(ph1) * 0.75f + sinf(ph1 * 2.0f) * 0.22f) * env * 1.15f;
        break;
      }
      case SFX_BUST: {
        // descending grumpy wah-wah buzz
        float f = (t < 0.20f) ? (260.0f - 40.0f * (t / 0.20f)) : (180.0f - 50.0f * ((t - 0.20f) / 0.25f));
        ph1 += 2.0f * (float)M_PI * f / sr;
        float env = (t < 0.015f) ? t / 0.015f : expf(-t * 3.0f);
        v = (sfxSaw(ph1) * 0.6f + sinf(ph1) * 0.4f) * env * 1.05f;
        break;
      }
      case SFX_BELL: {
        // v1.6.5 boxing ring bell: DING-DING-DING, each strike = inharmonic metallic
        // partials (~1180 / 2390 / 3520 / 4780 Hz) with exponential decay + strike click
        float lt = t;
        float amp = 1.0f;
        if (t >= 0.40f)      { lt = t - 0.40f; amp = 1.00f; }
        else if (t >= 0.20f) { lt = t - 0.20f; amp = 0.95f; }
        const float w = 2.0f * (float)M_PI;
        float beat = 1.0f + 0.12f * sinf(w * 3.1f * lt);  // slight shimmer
        v  = 0.62f * sinf(w * 1180.0f * lt) * expf(-lt * 5.5f) * beat;
        v += 0.50f * sinf(w * 2390.0f * lt) * expf(-lt * 8.0f);
        v += 0.38f * sinf(w * 3520.0f * lt) * expf(-lt * 11.0f);
        v += 0.26f * sinf(w * 4780.0f * lt) * expf(-lt * 15.0f);
        v += 0.14f * sinf(w *  612.0f * lt) * expf(-lt * 6.0f);   // body
        if (lt < 0.006f) v += nz * (1.0f - lt / 0.006f) * 0.8f;  // hammer click
        v *= amp * 1.15f;
        break;
      }
      default: break;
    }
    // gentle fade at the very end to avoid clicks
    if (u > 0.96f) v *= (1.0f - u) / 0.04f;
    v = sfxClip(v);
    out[i] = (int16_t)(v * 26000.0f);
  }
  return n;
}

static void playSfx(SfxType type) {
  if (!s_sfxBuf) return;
  size_t n = synthSfx(type, s_sfxBuf);
  Serial.printf("[AUDIO] SFX %d (%u samples)\n", (int)type, (unsigned)n);
  writePcmChunkAndLipSync(s_sfxBuf, n);
}

// Audio & Mic FreeRTOS Task pinned to Core 0
static void audioTaskLoop(void* arg) {
  static int32_t rxBuf[512]; // 256 stereo frames (~16 ms)
  float dcPrevIn = 0.0f, dcPrevOut = 0.0f;
  int loudStreak = 0;

  while (true) {
    if (s_otaPaused) {
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }
    // 1. Check for queued playback request
    PlayRequest req;
    if (!s_recording && xQueueReceive(s_playQueue, &req, 0) == pdTRUE) {
      s_playing = true;
      s_stopRequested = false;

      if (req.type == SRC_SFX) {
        playSfx((SfxType)req.sfx);
      } else if (req.type == SRC_TEST_TONE) {
        playAngryTestTone();
      } else if (req.type == SRC_MEM_WAV && req.memPtr && req.memLen > 44) {
        WavReader r;
        r.mem = req.memPtr;
        r.memLen = req.memLen;
        playWavStream(r);
      } else if (req.type == SRC_FILE_LFS || req.type == SRC_FILE_SD) {
        WavReader r;
        r.isSD = (req.type == SRC_FILE_SD);
        if (r.isSD && g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
        r.file = r.isSD ? SD.open(req.path, FILE_READ) : LittleFS.open(req.path, FILE_READ);
        if (r.isSD && g_spiMutex) xSemaphoreGive(g_spiMutex);
        if (r.file) {
          playWavStream(r);
          r.close();
        } else {
          playAngryTestTone();
        }
      }

      writeSilenceFrames(256);
      s_playing = false;
      s_mouthLevel = 0.0f;
      s_lastPlayEndMs = millis();
      loudStreak = 0;
      continue;
    }

    // 2. Read microphone from I2S RX (for Hold-to-Talk recording OR ambient noise trigger)
    size_t bytesRead = 0;
    esp_err_t err = i2s_channel_read(s_rxChan, rxBuf, sizeof(rxBuf), &bytesRead, pdMS_TO_TICKS(30));
    if (err == ESP_OK && bytesRead >= 16) {
      size_t frames = bytesRead / (2 * sizeof(int32_t));
      double sumSq = 0.0;
      for (size_t i = 0; i < frames; i++) {
        // Left channel 16-bit sample
        float x = (float)(int16_t)(rxBuf[i * 2] >> 16);
        // DC-blocking high-pass filter
        float y = x - dcPrevIn + 0.992f * dcPrevOut;
        dcPrevIn = x;
        dcPrevOut = y;
        if (y > 32767.0f) y = 32767.0f;
        if (y < -32768.0f) y = -32768.0f;
        int16_t clean = (int16_t)y;
        sumSq += (double)clean * (double)clean;

        if (s_recording && s_recBuf && s_recSamples < AUDIO_MAX_REC_SAMPLES) {
          s_recBuf[s_recSamples] = clean;
          s_recSamples = s_recSamples + 1;
        }
      }

      float rms = sqrtf((float)(sumSq / (double)frames)) / 8000.0f;
      if (rms > 1.0f) rms = 1.0f;
      s_micLevel = s_micLevel * 0.4f + rms * 0.6f;

      if (s_recording) {
        s_micBars[s_barIdx] = (uint8_t)constrain((int)(rms * 100.0f), 4, 100);
        s_barIdx = (s_barIdx + 1) & 31;
        if (s_recSamples >= AUDIO_MAX_REC_SAMPLES) {
          s_recording = false;
        }
      } else if (g_cfg.micTrigger && (millis() - s_lastPlayEndMs > 1800)) {
        // Sensitivity 1 (least sensitive -> 0.52) .. 10 (most sensitive -> 0.10)
        float thresh = 0.56f - (float)g_cfg.micSens * 0.046f;
        if (rms > thresh) {
          loudStreak++;
          if (loudStreak >= 4) {
            s_noiseTriggered = true;
            loudStreak = 0;
            s_lastPlayEndMs = millis(); // cooldown
          }
        } else if (loudStreak > 0) {
          loudStreak--;
        }
      }
    } else {
      vTaskDelay(pdMS_TO_TICKS(5));
    }
  }
}

bool audioInit() {
  s_sfxBuf = (int16_t*)heap_caps_malloc(SFX_MAX_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
  if (!s_sfxBuf) s_sfxBuf = (int16_t*)malloc(SFX_MAX_SAMPLES * sizeof(int16_t));
  // Allocate Hold-to-Talk recording buffer in PSRAM
  s_recBuf = (int16_t*)heap_caps_malloc(AUDIO_MAX_REC_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
  if (!s_recBuf) {
    Serial.println("[AUDIO] WARN: PSRAM rec buffer alloc failed!");
  }

  // 1. Configure ES8311 codec over Wire (I2C0, addr 0x18)
  s_esHandle = es8311_create(I2C_NUM_0, ES8311_ADDRRES_0);
  if (!s_esHandle) {
    Serial.println("[AUDIO] es8311_create failed!");
    return false;
  }

  const es8311_clock_config_t esClk = {
    .mclk_inverted = false,
    .sclk_inverted = false,
    .mclk_from_mclk_pin = false, // CRITICAL: Waveshare ESP32-Touch-LCD-3.5 has NO MCLK!
    .mclk_frequency = 0,
    .sample_frequency = AUDIO_SAMPLE_RATE
  };
  if (es8311_init(s_esHandle, &esClk, ES8311_RESOLUTION_32, ES8311_RESOLUTION_32) != ESP_OK) {
    Serial.println("[AUDIO] es8311_init failed!");
    return false;
  }
  es8311_voice_volume_set(s_esHandle, g_cfg.volume, nullptr);
  es8311_microphone_config(s_esHandle, false);
  es8311_microphone_gain_set(s_esHandle, ES8311_MIC_GAIN_30DB);

  // 2. Configure full-duplex I2S0 (16 kHz, 32-bit stereo -> BCLK = 1.024 MHz)
  i2s_chan_config_t chanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chanCfg.dma_desc_num = 6;
  chanCfg.dma_frame_num = 256;
  chanCfg.auto_clear = true;
  if (i2s_new_channel(&chanCfg, &s_txChan, &s_rxChan) != ESP_OK) {
    Serial.println("[AUDIO] i2s_new_channel failed!");
    return false;
  }

  i2s_std_config_t stdCfg = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = (gpio_num_t)PIN_I2S_BCLK,
      .ws   = (gpio_num_t)PIN_I2S_LRCLK,
      .dout = (gpio_num_t)PIN_I2S_DOUT,
      .din  = (gpio_num_t)PIN_I2S_DIN,
      .invert_flags = { false, false, false }
    }
  };
  if (i2s_channel_init_std_mode(s_txChan, &stdCfg) != ESP_OK ||
      i2s_channel_init_std_mode(s_rxChan, &stdCfg) != ESP_OK) {
    Serial.println("[AUDIO] i2s_channel_init_std_mode failed!");
    return false;
  }
  i2s_channel_enable(s_txChan);
  i2s_channel_enable(s_rxChan);

  s_playQueue = xQueueCreate(4, sizeof(PlayRequest));
  xTaskCreatePinnedToCore(audioTaskLoop, "hothead_audio", 6144, nullptr, 4, &s_audioTask, 0);
  Serial.println("[AUDIO] ES8311 + I2S0 16kHz full-duplex ready on Core 0");
  return true;
}

void audioSetVolume(uint8_t vol0to100) {
  g_cfg.volume = constrain(vol0to100, 10, 100);
  if (s_esHandle) {
    es8311_voice_volume_set(s_esHandle, g_cfg.volume, nullptr);
  }
}

bool audioPlayFile(const String& path, bool onSD) {
  if (!s_playQueue || s_recording) return false;
  audioStop();
  PlayRequest req = {};
  req.type = onSD ? SRC_FILE_SD : SRC_FILE_LFS;
  strncpy(req.path, path.c_str(), sizeof(req.path) - 1);
  return xQueueSend(s_playQueue, &req, pdMS_TO_TICKS(20)) == pdTRUE;
}

bool audioPlayCategory(ClipCategory cat) {
  ClipEntry entry;
  if (!clipBankPickRandom(cat, entry)) {
    audioPlayTestTone();
    return false;
  }
  Serial.printf("[AUDIO] Playing [%s] -> %s (%s)\n",
                clipCategoryName(cat), entry.path.c_str(), entry.onSD ? "SD" : "LFS");
  return audioPlayFile(entry.path, entry.onSD);
}

static bool queueSfxThenClip(SfxType sfx, const ClipEntry* entry) {
  if (!s_playQueue || s_recording) return false;
  audioStop();
  PlayRequest req = {};
  req.type = SRC_SFX;
  req.sfx = (uint8_t)sfx;
  bool ok = xQueueSend(s_playQueue, &req, pdMS_TO_TICKS(20)) == pdTRUE;
  if (entry) {
    PlayRequest c = {};
    c.type = entry->onSD ? SRC_FILE_SD : SRC_FILE_LFS;
    strncpy(c.path, entry->path.c_str(), sizeof(c.path) - 1);
    ok = (xQueueSend(s_playQueue, &c, pdMS_TO_TICKS(20)) == pdTRUE) && ok;
  }
  return ok;
}

bool audioPlaySfxAndCategory(SfxType sfx, ClipCategory cat) {
  ClipEntry entry;
  if (clipBankPickRandom(cat, entry)) {
    Serial.printf("[AUDIO] Prank SFX %d + [%s] -> %s\n", (int)sfx, clipCategoryName(cat), entry.path.c_str());
    return queueSfxThenClip(sfx, &entry);
  }
  return queueSfxThenClip(sfx, nullptr);
}

bool audioPlaySfxThenFile(SfxType sfx, const String& path, bool onSD) {
  ClipEntry e;
  e.path = path;
  e.onSD = onSD;
  return queueSfxThenClip(sfx, &e);
}

bool audioPlaySfxOnly(SfxType sfx) {
  if (s_otaPaused) return false;
  return queueSfxThenClip(sfx, nullptr);
}

void audioSetOtaPause(bool paused) {
  s_otaPaused = paused;
  if (paused) {
    s_recording = false;
    audioStop();
  }
}

bool audioPlayMemoryWav(const uint8_t* wavData, size_t wavLen) {
  if (!s_playQueue || !wavData || wavLen < 44) return false;
  audioStop();
  PlayRequest req = {};
  req.type = SRC_MEM_WAV;
  req.memPtr = wavData;
  req.memLen = wavLen;
  return xQueueSend(s_playQueue, &req, pdMS_TO_TICKS(50)) == pdTRUE;
}

void audioPlayTestTone() {
  if (!s_playQueue || s_recording) return;
  audioStop();
  PlayRequest req = {};
  req.type = SRC_TEST_TONE;
  xQueueSend(s_playQueue, &req, pdMS_TO_TICKS(20));
}

void audioStop() {
  s_stopRequested = true;
  if (s_playQueue) xQueueReset(s_playQueue);
}

bool  audioIsPlaying()    { return s_playing || (s_playQueue && uxQueueMessagesWaiting(s_playQueue) > 0); }
float audioGetMouthLevel(){ return s_mouthLevel; }
float audioGetMicLevel()  { return s_micLevel; }

bool audioConsumeNoiseTrigger() {
  if (s_noiseTriggered) {
    s_noiseTriggered = false;
    return true;
  }
  return false;
}

bool audioStartRecording() {
  if (!s_recBuf) return false;
  audioStop();
  for (int i = 0; i < 32; i++) s_micBars[i] = 4;
  s_recSamples = 0;
  s_recording = true;
  return true;
}

void audioStopRecording() {
  s_recording = false;
}

bool audioIsRecording() { return s_recording; }
uint32_t audioGetRecordedSamples() { return s_recSamples; }
const int16_t* audioGetRecordedBuffer() { return s_recBuf; }

void audioGetMicBars(uint8_t outBars[32]) {
  uint8_t start = s_barIdx;
  for (int i = 0; i < 32; i++) {
    outBars[i] = s_micBars[(start + i) & 31];
  }
}
