#pragma once
#include <Arduino.h>
#include "clip_bank.h"

#define AUDIO_SAMPLE_RATE    16000
#define AUDIO_MAX_REC_SECS   6
#define AUDIO_MAX_REC_SAMPLES (AUDIO_SAMPLE_RATE * AUDIO_MAX_REC_SECS)

bool  audioInit();
void  audioSetVolume(uint8_t vol0to100);
bool  audioPlayFile(const String& path, bool onSD);
bool  audioPlayCategory(ClipCategory cat);

// v1.3 synthesized prank sound effects (16 kHz mono, generated in firmware)
enum SfxType : uint8_t {
  SFX_WATER = 0,
  SFX_HORN,
  SFX_WRENCH,
  SFX_SPLAT,
  SFX_CAP,
  SFX_UNPLUG,
  SFX_PLUG_IN,
  SFX_LOW_BATT,
  SFX_SPARK_HIT,
  SFX_SPARK_MISS,
  SFX_CARD_DEAL,
  SFX_WIN,
  SFX_BUST,
  SFX_BELL,      // v1.6.5 boxing ring bell (fight rounds / K.O.)
  SFX_COUNT
};
// Plays the SFX, then immediately a shuffled clip from cat (interrupts current playback)
bool  audioPlaySfxAndCategory(SfxType sfx, ClipCategory cat);
// Plays the SFX, then a specific clip (used to chain a meltdown after the prank sound)
bool  audioPlaySfxThenFile(SfxType sfx, const String& path, bool onSD);
bool  audioPlaySfxOnly(SfxType sfx);
void  audioSetOtaPause(bool paused);
bool  audioPlayMemoryWav(const uint8_t* wavData, size_t wavLen);
void  audioPlayTestTone();
void  audioStop();

bool  audioIsPlaying();
float audioGetMouthLevel();     // 0.0 .. 1.0 real-time lip-sync envelope
float audioGetMicLevel();       // 0.0 .. 1.0 live mic level
bool  audioConsumeNoiseTrigger();

// Hold-to-Talk Recording
bool  audioStartRecording();
void  audioStopRecording();
bool  audioIsRecording();
uint32_t audioGetRecordedSamples();
const int16_t* audioGetRecordedBuffer();
void  audioGetMicBars(uint8_t outBars[32]);
