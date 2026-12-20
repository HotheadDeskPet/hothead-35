#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <LittleFS.h>
#include <Arduino_GFX_Library.h>
#include "TCA9554.h"
#ifndef XPOWERS_CHIP_AXP2101
#define XPOWERS_CHIP_AXP2101
#endif
#include "XPowersLib.h"

#include "board_pins.h"
#include "config_store.h"
#include "clip_bank.h"
#include "audio_engine.h"
#include "face_renderer.h"
#include "web_portal.h"
#include "clock_weather.h"
#include "mini_games.h"
#include "roster_pack.h"
#include "screensaver.h"
#include <time.h>

SemaphoreHandle_t g_spiMutex = nullptr;
bool g_sdMounted = false;
bool g_littleFsMounted = false;

static TCA9554 s_tca(I2C_ADDR_TCA9554);
static XPowersPMU s_pmu;
static bool s_pmuReady = false;

static Arduino_DataBus* s_bus = nullptr;
static Arduino_GFX*     s_gfx = nullptr;

static FaceState s_face;
static uint32_t s_lastFrameMs = 0;
static uint32_t s_lastBatMs   = 0;
static uint32_t s_lastVbusMs  = 0;
static uint32_t s_lastLookMs  = 0;
static uint32_t s_meltdownCooldownUntilMs = 0;

// v1.4 Charger / Unplug / Low-Battery state (800 ms VBUS debounce)
static bool     s_vbusInit = false;
static bool     s_vbusStable = false;
static bool     s_vbusPending = false;
static uint32_t s_vbusPendingSinceMs = 0;
static bool     s_lowBattAlerted = false;

// v1.4 FT6336 Touch polling (60 Hz), 55 ms release debounce, I2C error recovery, swipe tracking
static uint32_t s_lastTouchPollMs = 0;
static uint32_t s_lastRawTouchMs  = 0;
static bool     s_touchDebounced  = false;
static int16_t  s_lastTx = 0, s_lastTy = 0;
static uint8_t  s_touchI2cErrors  = 0;

static bool     s_wasTouching = false;
static bool     s_holdingTalk = false;
static uint32_t s_lastTapMs   = 0;
static int16_t  s_touchDownX  = 0, s_touchDownY = 0;
static bool     s_downHandled = false; // true if finger-down already acted (e.g. button bar)

// AI banner tracking

static int16_t s_calRawX[4], s_calRawY[4];
static uint32_t s_bootBtnDownMs = 0;

static uint8_t s_blCurrent = 90;
static void applyBacklight() {
  s_blCurrent = g_cfg.brightness;
  uint8_t duty = (uint8_t)map(constrain(g_cfg.brightness, 15, 100), 0, 100, 0, 255);
  ledcWrite(PIN_LCD_BL, duty);
}

// ---------------------------------------------------------------------------
// v1.6.3 Screensaver idle / wake / backlight dimming
// ---------------------------------------------------------------------------
static uint32_t s_lastActivityMs = 0;
static bool     s_ssAbsorbTouch  = false;  // swallow the wake-up tap
static uint8_t  s_blTarget  = 0;
static uint32_t s_blFadeMs  = 0;

static void setBacklightPct(uint8_t pct) {
  s_blCurrent = pct;
  ledcWrite(PIN_LCD_BL, (uint8_t)map(constrain((int)pct, 0, 100), 0, 100, 0, 255));
}

static ScreensaverStatus ssStatus() {
  ScreensaverStatus st;
  st.batteryPct = s_face.batteryPct;
  st.charging   = s_face.charging || s_face.usbPlugged;
  st.wifi       = webPortalIsWifiConnected();
  return st;
}

static void ssWake() {
  if (!screensaverIsActive()) return;
  screensaverExit();
  setBacklightPct(g_cfg.brightness);
  s_blTarget = g_cfg.brightness;
  faceRender(s_face);
  s_lastActivityMs = millis();
}

static void ssEnter(int mode) {
  if (screensaverIsActive()) screensaverExit();
  screensaverEnter(mode, ssStatus());
  s_blTarget = g_cfg.ssBright;
}

// ---------------------------------------------------------------------------
// v1.4 FT6336 Touch Controller Init & Resilient I2C Read
// ---------------------------------------------------------------------------
static bool ft6336WriteReg(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(I2C_ADDR_FT6336);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission(true) == 0;
}

static bool ft6336ReadReg(uint8_t reg, uint8_t& out) {
  Wire.beginTransmission(I2C_ADDR_FT6336);
  Wire.write(reg);
  if (Wire.endTransmission(true) != 0) return false;
  if (Wire.requestFrom((uint8_t)I2C_ADDR_FT6336, (uint8_t)1) != 1) return false;
  out = Wire.read();
  return true;
}

static void initFT6336() {
  uint8_t vendorId = 0, chipId = 0;
  bool okVen  = ft6336ReadReg(0xA8, vendorId);
  bool okChip = ft6336ReadReg(0xA3, chipId);
  bool okCtrl = ft6336WriteReg(0x86, 0x00); // Active mode (never drop to Monitor mode)
  bool okTh   = ft6336WriteReg(0x80, 18);   // Sensitive touch threshold for light finger taps
  bool okPer  = ft6336WriteReg(0x88, 0x06); // ~60 Hz active scan rate
  bool okMode = ft6336WriteReg(0xA4, 0x00); // Polling mode
  Serial.printf("[TOUCH] FT6336 init: vendor=0x%02X(%d) chip=0x%02X(%d) CTRL=%d TH=18(%d) PER=%d GMODE=%d\n",
                vendorId, okVen ? 1 : 0, chipId, okChip ? 1 : 0,
                okCtrl ? 1 : 0, okTh ? 1 : 0, okPer ? 1 : 0, okMode ? 1 : 0);
}

static void resetAndRecoverFT6336() {
  Serial.println("[TOUCH] Too many I2C errors — resetting FT6336 via EXIO_TOUCH_RST...");
  s_tca.write1(EXIO_TOUCH_RST, 0);
  delay(20);
  s_tca.write1(EXIO_TOUCH_RST, 1);
  delay(300);
  initFT6336();
}

// Returns: 1 = touch present, 0 = no touch (I2C OK), -1 = I2C error
static int readFT6336RawStatus(int16_t& rawX, int16_t& rawY) {
  Wire.beginTransmission(I2C_ADDR_FT6336);
  Wire.write(0x02);
  if (Wire.endTransmission(true) != 0) return -1;
  if (Wire.requestFrom((uint8_t)I2C_ADDR_FT6336, (uint8_t)5) != 5) return -1;

  uint8_t tdStatus = Wire.read() & 0x0F;
  uint8_t xh = Wire.read();
  uint8_t xl = Wire.read();
  uint8_t yh = Wire.read();
  uint8_t yl = Wire.read();

  if (tdStatus == 0 || tdStatus > 2) return 0;
  rawX = ((xh & 0x0F) << 8) | xl;
  rawY = ((yh & 0x0F) << 8) | yl;
  return 1;
}

static void mapRawTouch(int16_t rawX, int16_t rawY, int16_t& outX, int16_t& outY) {
  if (g_cfg.touchCalValid && g_cfg.tcX1 != g_cfg.tcX0 && g_cfg.tcY1 != g_cfg.tcY0) {
    int32_t u = g_cfg.tcSwapXY ? rawY : rawX;
    int32_t v = g_cfg.tcSwapXY ? rawX : rawY;
    int32_t sx = 36 + (u - g_cfg.tcX0) * (444 - 36) / (g_cfg.tcX1 - g_cfg.tcX0);
    int32_t sy = 36 + (v - g_cfg.tcY0) * (284 - 36) / (g_cfg.tcY1 - g_cfg.tcY0);
    outX = (int16_t)constrain(sx, 0, SCREEN_W - 1);
    outY = (int16_t)constrain(sy, 0, SCREEN_H - 1);
    return;
  }
  if (!g_cfg.flipScreen) {
    outX = constrain(479 - rawY, 0, SCREEN_W - 1);
    outY = constrain(rawX, 0, SCREEN_H - 1);
  } else {
    outX = constrain(rawY, 0, SCREEN_W - 1);
    outY = constrain(319 - rawX, 0, SCREEN_H - 1);
  }
}

// 60 Hz polled touch with 55 ms release debounce + automatic I2C error recovery
static bool pollTouchDebounced(uint32_t now, int16_t& outX, int16_t& outY) {
  if (now - s_lastTouchPollMs >= 16) {
    s_lastTouchPollMs = now;
    int16_t rx = 0, ry = 0;
    int st = readFT6336RawStatus(rx, ry);
    if (st == 1) {
      s_touchI2cErrors = 0;
      mapRawTouch(rx, ry, s_lastTx, s_lastTy);
      s_lastRawTouchMs = now;
      s_touchDebounced = true;
    } else if (st == 0) {
      s_touchI2cErrors = 0;
      if (s_touchDebounced && (now - s_lastRawTouchMs >= 55)) {
        s_touchDebounced = false;
      }
    } else {
      // I2C error: do not immediately drop touch; recover if >15 consecutive errors
      if (++s_touchI2cErrors > 15) {
        s_touchI2cErrors = 0;
        s_touchDebounced = false;
        resetAndRecoverFT6336();
      } else if (s_touchDebounced && (now - s_lastRawTouchMs >= 120)) {
        s_touchDebounced = false;
      }
    }
  }
  outX = s_lastTx;
  outY = s_lastTy;
  return s_touchDebounced;
}

static void initPMU() {
  if (!s_pmu.begin(Wire, AXP2101_SLAVE_ADDRESS, PIN_I2C_SDA, PIN_I2C_SCL)) {
    Serial.println("[PMU] AXP2101 not detected (continuing on default rails)");
    return;
  }
  s_pmuReady = true;
  s_pmu.setVbusVoltageLimit(XPOWERS_AXP2101_VBUS_VOL_LIM_4V36);
  s_pmu.setVbusCurrentLimit(XPOWERS_AXP2101_VBUS_CUR_LIM_1500MA);
  s_pmu.setSysPowerDownVoltage(2600);
  s_pmu.setDC1Voltage(3300);
  s_pmu.setDC2Voltage(1000);
  s_pmu.setDC3Voltage(3300);
  s_pmu.setDC4Voltage(1000);
  s_pmu.setDC5Voltage(3300);
  s_pmu.setALDO1Voltage(3300);
  s_pmu.setALDO2Voltage(3300);
  s_pmu.setALDO3Voltage(3300);
  s_pmu.setALDO4Voltage(3300);
  s_pmu.setBLDO1Voltage(3300);
  s_pmu.setBLDO2Voltage(3300);
  s_pmu.setCPUSLDOVoltage(1000);
  s_pmu.setDLDO1Voltage(3300);
  s_pmu.setDLDO2Voltage(3300);
  s_pmu.enableDC2(); s_pmu.enableDC3(); s_pmu.enableDC4(); s_pmu.enableDC5();
  s_pmu.enableALDO1(); s_pmu.enableALDO2(); s_pmu.enableALDO3(); s_pmu.enableALDO4();
  s_pmu.enableBLDO1(); s_pmu.enableBLDO2(); s_pmu.enableCPUSLDO();
  s_pmu.enableDLDO1(); s_pmu.enableDLDO2();
  s_pmu.disableTSPinMeasure();
  s_pmu.enableBattDetection();
  s_pmu.enableBattVoltageMeasure();
  s_pmu.enableVbusVoltageMeasure();
  Serial.printf("[PMU] AXP2101 ready (chip ID 0x%02X)\n", s_pmu.getChipID());
}

// ---------------------------------------------------------------------------
// v1.4 OTA On-Screen Progress Callback
// ---------------------------------------------------------------------------
void hotheadOnOtaProgress(bool active, int percent, const char* status) {
  s_face.otaActive  = active;
  s_face.otaPercent = percent;
  s_face.otaStatus  = status ? String(status) : "";
  faceRender(s_face);
}

// ---------------------------------------------------------------------------
// v1.3 Prank / Torment Mode
// ---------------------------------------------------------------------------
static volatile int8_t s_remotePrank = -1;
static volatile bool s_ssRemoteWake = false; // v1.6.3
static uint8_t s_splatToggle = 0;

void hotheadQueueRemotePrank(const String& type) {
  s_ssRemoteWake = true;
  String t = type;
  t.toLowerCase();
  if (t == "water")       s_remotePrank = PRANK_WATER;
  else if (t == "horn")   s_remotePrank = PRANK_HORN;
  else if (t == "wrench") s_remotePrank = PRANK_WRENCH;
  else if (t == "splat")  s_remotePrank = PRANK_SPLAT;
  else if (t == "cap")    s_remotePrank = PRANK_CAP;
}


// ---------------------------------------------------------------------------
// v1.6 4-Character Roster, 6-Matchup Fight Mode & Real-World Alerts Engine
// v1.6.5: 3-round bouts with ring bell, HP bars, hit shake and K.O. winner
// ---------------------------------------------------------------------------
static volatile bool s_fightActive = false;
static FightArg s_curFight;
static uint8_t  s_fightTurnIdx = 0;
static bool     s_fightWaitGap = false;
static uint32_t s_fightGapUntilMs = 0;
static String   s_remoteAction = "";

enum FightPhase : uint8_t {
  FIGHT_IDLE = 0,
  FIGHT_BELL_SPLASH,
  FIGHT_PLAYING_TURN,
  FIGHT_TURN_GAP,
  FIGHT_KO_DONE
};
static const uint8_t  kFightTotalRounds   = 3;
static const uint8_t  kFightMaxUsed       = 4;
static const uint32_t kFightSplashMs      = 900;
static const uint32_t kFightTurnGapMs     = 260;
static const uint32_t kFightAudioGuardMs  = 600;   // let the Core 0 audio task start the clip
static const uint32_t kFightHitMs         = 450;

static FightPhase s_fightPhase = FIGHT_IDLE;
static uint8_t  s_fightRound = 1;
static String   s_fightUsedExchanges[kFightMaxUsed];
static uint8_t  s_fightUsedCount = 0;
static uint8_t  s_fightHpLeft = 100;
static uint8_t  s_fightHpRight = 100;
static uint8_t  s_fightHitSlot = 0;
static uint32_t s_fightHitUntilMs = 0;
static uint8_t  s_fightWinner = 0;        // planned/actual winner slot: 1 = left, 2 = right
static uint32_t s_fightPhaseStartMs = 0;
static uint32_t s_fightTurnQueuedMs = 0;
// HP schedule: [round 0..2][0 = left, 1 = right] HP at the END of that round
static uint8_t  s_fightHpPlan[3][2];
static uint8_t  s_fightRoundStartHp[2];
static uint8_t  s_fightHitsTotal[2];      // hits each slot takes during the current round
static uint8_t  s_fightHitsDone[2];
// v1.6.6: SMACK LEFT / SMACK RIGHT damage buttons
static const uint8_t  kSmackDamage      = 22;
static const uint8_t  kSmackHotheadFloor = 15;   // Fight rule: Hothead can never be K.O.'d
static const uint32_t kSmackCooldownMs  = 380;
static const uint32_t kSmackFxMs        = 800;
static uint32_t s_smackLastMs[2] = {0, 0};
static bool     s_smackEver[2]   = {false, false};

void hotheadQueueRemoteAction(const String& action) {
  s_ssRemoteWake = true;
  s_remoteAction = action;
}

static void stopFight(); // v1.6.5 forward decl

static void playChillCat(ChillCat cat) {
  uint32_t now = millis();
  if (!chillPackReady()) {
    s_face.bannerText = "INSERT SD CARD FOR CHILL GUY PACK!";
    s_face.bannerUntilMs = now + 3500;
    return;
  }
  String path, cap;
  if (chillPickClip(cat, path, cap)) {
    s_face.bannerText = cap;
    s_face.bannerUntilMs = now + 5000;
    s_face.chill = min(100.0f, s_face.chill + 4.0f);
    audioPlayFile(path, true);
  }
}

static void triggerChillPrank(PrankType p) {
  uint32_t now = millis();
  s_face.prank = p;
  s_face.prankStartMs = now;
  s_face.prankUntilMs = now + facePrankDurationMs(p);
  if (p == PRANK_SPLAT) s_face.prankVariant = (s_splatToggle++) & 1;
  s_face.chill = max(35.0f, s_face.chill - 8.0f);

  SfxType sfx = SFX_WATER;
  ChillCat cat = SH_PRANK_WATER;
  switch (p) {
    case PRANK_WATER:  sfx = SFX_WATER;  cat = SH_PRANK_WATER;  break;
    case PRANK_HORN:   sfx = SFX_HORN;   cat = SH_PRANK_HORN;   break;
    case PRANK_WRENCH: sfx = SFX_WRENCH; cat = SH_PRANK_WRENCH; break;
    case PRANK_SPLAT:  sfx = SFX_SPLAT;  cat = SH_PRANK_SPLAT;  break;
    case PRANK_CAP:    sfx = SFX_CAP;    cat = SH_PRANK_CAP;    break;
    default: break;
  }
  String path, cap;
  if (chillPickClip(cat, path, cap)) {
    s_face.bannerText = cap;
    s_face.bannerUntilMs = now + 5000;
    audioPlaySfxThenFile(sfx, path, true);
  } else {
    audioPlaySfxOnly(sfx);
    s_face.bannerText = "INSERT SD CARD FOR CHILL GUY PACK!";
    s_face.bannerUntilMs = now + 3000;
  }
}

static void playHipsterCat(HipsterCat cat, const String& customBanner = "") {
  uint32_t now = millis();
  if (!hipsterPackReady()) {
    s_face.bannerText = customBanner.length() ? customBanner : String("INSERT SD CARD FOR HIPSTER PACK!");
    s_face.bannerUntilMs = now + 3500;
    return;
  }
  String path, cap;
  if (hipsterPickClip(cat, path, cap)) {
    s_face.bannerText = customBanner.length() ? customBanner : cap;
    s_face.bannerUntilMs = now + 6000;
    s_face.snark = min(100.0f, s_face.snark + 6.0f);
    audioPlayFile(path, true);
  }
}

static void triggerHipsterPrank(PrankType p) {
  uint32_t now = millis();
  s_face.prank = p;
  s_face.prankStartMs = now;
  s_face.prankUntilMs = now + facePrankDurationMs(p);
  if (p == PRANK_SPLAT) s_face.prankVariant = (s_splatToggle++) & 1;
  s_face.snark = max(25.0f, s_face.snark - 8.0f);

  SfxType sfx = SFX_WATER;
  HipsterCat cat = DM_PRANK_WATER;
  switch (p) {
    case PRANK_WATER:  sfx = SFX_WATER;  cat = DM_PRANK_WATER;  break;
    case PRANK_HORN:   sfx = SFX_HORN;   cat = DM_PRANK_HORN;   break;
    case PRANK_WRENCH: sfx = SFX_WRENCH; cat = DM_PRANK_WRENCH; break;
    case PRANK_SPLAT:  sfx = SFX_SPLAT;  cat = DM_PRANK_SPLAT;  break;
    case PRANK_CAP:    sfx = SFX_CAP;    cat = DM_PRANK_CAP;    break;
    default: break;
  }
  String path, cap;
  if (hipsterPickClip(cat, path, cap)) {
    s_face.bannerText = cap;
    s_face.bannerUntilMs = now + 5000;
    audioPlaySfxThenFile(sfx, path, true);
  } else {
    audioPlaySfxOnly(sfx);
  }
}

static void playGrumpyCat(GrumpyCat cat, const String& customBanner = "") {
  uint32_t now = millis();
  if (!grumpyPackReady()) {
    s_face.bannerText = customBanner.length() ? customBanner : String("INSERT SD CARD FOR GRUMPY PACK!");
    s_face.bannerUntilMs = now + 3500;
    return;
  }
  String path, cap;
  if (grumpyPickClip(cat, path, cap)) {
    s_face.bannerText = customBanner.length() ? customBanner : cap;
    s_face.bannerUntilMs = now + 6000;
    s_face.grumpMeter = min(100.0f, s_face.grumpMeter + 6.0f);
    audioPlayFile(path, true);
  }
}

static void triggerGrumpyPrank(PrankType p) {
  uint32_t now = millis();
  s_face.prank = p;
  s_face.prankStartMs = now;
  s_face.prankUntilMs = now + facePrankDurationMs(p);
  if (p == PRANK_SPLAT) s_face.prankVariant = (s_splatToggle++) & 1;
  s_face.grumpMeter = max(35.0f, s_face.grumpMeter - 6.0f);

  SfxType sfx = SFX_WATER;
  GrumpyCat cat = MG_PRANK_WATER;
  switch (p) {
    case PRANK_WATER:  sfx = SFX_WATER;  cat = MG_PRANK_WATER;  break;
    case PRANK_HORN:   sfx = SFX_HORN;   cat = MG_PRANK_HORN;   break;
    case PRANK_WRENCH: sfx = SFX_WRENCH; cat = MG_PRANK_WRENCH; break;
    case PRANK_SPLAT:  sfx = SFX_SPLAT;  cat = MG_PRANK_SPLAT;  break;
    case PRANK_CAP:    sfx = SFX_CAP;    cat = MG_PRANK_CAP;    break;
    default: break;
  }
  String path, cap;
  if (grumpyPickClip(cat, path, cap)) {
    s_face.bannerText = cap;
    s_face.bannerUntilMs = now + 5000;
    audioPlaySfxThenFile(sfx, path, true);
  } else {
    audioPlaySfxOnly(sfx);
  }
}

static void enterSoloChar(RosterChar ch, bool speakIntro = true) {
  stopFight();
  s_face.prankBarOpen = false;
  if (ch == CHAR_HOTHEAD) {
    s_face.screen = UI_FACE;
    if (speakIntro) audioPlayCategory(CAT_BOOT);
  } else if (ch == CHAR_CHILL) {
    s_face.screen = UI_CHILL;
    if (speakIntro) playChillCat(SH_CHILL);
  } else if (ch == CHAR_HIPSTER) {
    s_face.screen = UI_HIPSTER;
    if (speakIntro) playHipsterCat(DM_HOTTAKE);
  } else if (ch == CHAR_GRUMPY) {
    s_face.screen = UI_GRUMPY;
    if (speakIntro) playGrumpyCat(MG_RANT);
  }
}

static void fightSyncFace() {
  s_face.fightRound        = s_fightRound;
  s_face.fightRoundTotal   = kFightTotalRounds;
  // v1.6.6: HP only ever goes down during a bout. Smack damage can pull a fighter
  // below the round plan; never let a later redraw/sync raise it back up.
  if (s_fightPhase != FIGHT_IDLE) {
    if (s_fightHpLeft  > s_face.fightHpLeft)  s_fightHpLeft  = s_face.fightHpLeft;
    if (s_fightHpRight > s_face.fightHpRight) s_fightHpRight = s_face.fightHpRight;
  }
  s_face.fightHpLeft       = s_fightHpLeft;
  s_face.fightHpRight      = s_fightHpRight;
  s_face.fightHitSlot      = s_fightHitSlot;
  s_face.fightHitUntilMs   = s_fightHitUntilMs;
  s_face.fightWinner       = (s_fightPhase == FIGHT_KO_DONE) ? s_fightWinner : 0;
}

static void stopFight() {
  s_fightActive = false;
  s_fightWaitGap = false;
  s_fightPhase = FIGHT_IDLE;
  s_fightRound = 1;
  s_fightUsedCount = 0;
  for (uint8_t i = 0; i < kFightMaxUsed; i++) s_fightUsedExchanges[i] = "";
  s_fightHpLeft = 100;
  s_fightHpRight = 100;
  s_fightHitSlot = 0;
  s_fightHitUntilMs = 0;
  s_fightWinner = 0;
  s_face.fightSpeaker = 0;
  s_face.fightTurnIdx = 0;
  s_face.fightTurnTotal = 0;
  s_face.fightWinner = 0;
  s_face.fightHitSlot = 0;
  s_face.fightHitUntilMs = 0;
  s_face.fightSplashText = "";
  s_face.fightSplashUntilMs = 0;
  s_face.fightRound = 0;
  s_face.fightRoundTotal = 0;
  s_face.fightHpLeft = 100;
  s_face.fightHpRight = 100;
  s_face.fightSmackSlot = 0;      // v1.6.6
  s_face.fightSmackUntilMs = 0;
}

// Build the end-of-round HP plan. winnerSlot: 1 = left, 2 = right.
static void fightPlanHp(uint8_t winnerSlot, bool hotheadBout) {
  uint8_t w = winnerSlot - 1;      // index of winner
  uint8_t l = 1 - w;               // index of loser
  uint8_t wEnd, l1, l2, w1, w2;
  if (hotheadBout) {
    // Hothead always wins: opponent chips him to ~45-60% by end of round 2, then K.O.
    wEnd = 45 + (esp_random() % 16);          // 45..60
    w1   = 76 + (esp_random() % 11);          // 76..86
    w2   = wEnd;
    l1   = 68 + (esp_random() % 13);          // 68..80
    l2   = 36 + (esp_random() % 13);          // 36..48
  } else {
    // Either side can win: winner limps out at 20-50%, loser hits 0 on the last turn
    wEnd = 20 + (esp_random() % 31);          // 20..50
    w2   = 45 + (esp_random() % 16);          // 45..60
    if (w2 < wEnd + 6) w2 = wEnd + 6;
    w1   = 74 + (esp_random() % 11);          // 74..84
    if (w1 < w2 + 6) w1 = w2 + 6;
    l1   = 64 + (esp_random() % 13);          // 64..76
    l2   = 30 + (esp_random() % 13);          // 30..42
  }
  s_fightHpPlan[0][w] = w1;  s_fightHpPlan[0][l] = l1;
  s_fightHpPlan[1][w] = w2;  s_fightHpPlan[1][l] = l2;
  s_fightHpPlan[2][w] = wEnd; s_fightHpPlan[2][l] = 0;
}

static uint8_t fightSlotOfSpeaker(char speaker) {
  char leftCode = rosterCharCode((RosterChar)s_face.fightLeft);
  return (speaker == leftCode) ? 1 : 2;
}

// Pick an exchange for this round that hasn't been used yet in this bout.
static bool fightPickRoundExchange() {
  RosterChar a = (RosterChar)s_face.fightLeft;
  RosterChar b = (RosterChar)s_face.fightRight;
  FightArg cand;
  bool got = false;
  for (int attempt = 0; attempt < 8; attempt++) {
    if (!rosterPickFight(a, b, cand)) return false;
    got = true;
    String key = cand.turnCount ? cand.turns[0].path : cand.id;
    bool dup = false;
    for (uint8_t i = 0; i < s_fightUsedCount; i++) {
      if (s_fightUsedExchanges[i] == key) { dup = true; break; }
    }
    if (!dup) break;
  }
  if (!got || cand.turnCount == 0) return false;
  s_curFight = cand;
  if (s_fightUsedCount < kFightMaxUsed) {
    s_fightUsedExchanges[s_fightUsedCount++] = cand.turnCount ? cand.turns[0].path : cand.id;
  }
  return true;
}

static void fightBeginRound(uint8_t round) {
  uint32_t now = millis();
  s_fightRound = round;
  s_fightTurnIdx = 0;
  s_fightWaitGap = false;
  s_fightHitSlot = 0;
  s_face.fightSpeaker = 0;
  s_face.fightTurnIdx = 0;
  s_face.fightTurnTotal = 0;
  if (!fightPickRoundExchange()) {
    s_fightPhase = FIGHT_IDLE;
    s_fightActive = false;
    s_face.bannerText = "NO FIGHT CLIPS ON SD FOR THIS MATCHUP!";
    s_face.bannerUntilMs = now + 3500;
    fightSyncFace();
    return;
  }
  // Count how many hits each slot will take this round (a speaker hits the other slot)
  s_fightHitsTotal[0] = s_fightHitsTotal[1] = 0;
  s_fightHitsDone[0] = s_fightHitsDone[1] = 0;
  for (uint8_t i = 0; i < s_curFight.turnCount; i++) {
    uint8_t victim = (fightSlotOfSpeaker(s_curFight.turns[i].speaker) == 1) ? 1 : 0;
    s_fightHitsTotal[victim]++;
  }
  s_fightRoundStartHp[0] = s_fightHpLeft;
  s_fightRoundStartHp[1] = s_fightHpRight;

  s_fightPhase = FIGHT_BELL_SPLASH;
  s_fightPhaseStartMs = now;
  s_fightActive = true;
  if (round <= 1)      s_face.fightSplashText = "ROUND 1 - FIGHT!";
  else if (round == 2) s_face.fightSplashText = "ROUND 2!";
  else                 s_face.fightSplashText = "FINAL ROUND!";
  s_face.fightSplashUntilMs = now + kFightSplashMs;
  s_face.bannerText = s_face.fightSplashText;
  s_face.bannerUntilMs = now + kFightSplashMs;
  fightSyncFace();
  audioPlaySfxOnly(SFX_BELL);
}

static void startFightTurn(uint8_t idx) {
  if (idx >= s_curFight.turnCount) return;
  uint32_t now = millis();
  const FightTurn& t = s_curFight.turns[idx];
  s_fightTurnIdx = idx;
  s_fightWaitGap = false;
  s_fightPhase = FIGHT_PLAYING_TURN;
  s_fightTurnQueuedMs = now;
  s_face.fightTurnIdx = idx;
  s_face.fightTurnTotal = s_curFight.turnCount;
  uint8_t spk = fightSlotOfSpeaker(t.speaker);
  s_face.fightSpeaker = spk;

  // The other fighter takes the hit: shake + red flash + HP drop
  uint8_t victim = (spk == 1) ? 2 : 1;
  uint8_t vi = victim - 1;
  s_fightHitSlot = victim;
  s_fightHitUntilMs = now + kFightHitMs;
  s_fightHitsDone[vi]++;
  int startHp = s_fightRoundStartHp[vi];
  int endHp   = s_fightHpPlan[s_fightRound - 1][vi];
  int total   = s_fightHitsTotal[vi] ? s_fightHitsTotal[vi] : 1;
  int done    = s_fightHitsDone[vi];
  int hp = startHp - ((startHp - endHp) * done) / total;
  if (s_fightRound >= kFightTotalRounds && victim != s_fightWinner && done >= total) hp = 0;
  hp = constrain(hp, 0, 100);
  // v1.6.6: smack damage may have dropped this fighter below the planned curve; never heal
  int curHp = (vi == 0) ? s_fightHpLeft : s_fightHpRight;
  if (hp > curHp) hp = curHp;
  if (vi == 0) s_fightHpLeft = (uint8_t)hp; else s_fightHpRight = (uint8_t)hp;

  if (t.speaker == 'H') s_face.rage = 85.0f;
  s_face.bannerText = t.caption;
  s_face.bannerUntilMs = now + 9000;
  fightSyncFace();
  audioPlayFile(t.path, true);
}

static void fightFinishKO() {
  uint32_t now = millis();
  s_fightPhase = FIGHT_KO_DONE;
  s_fightActive = false;          // screensaver may engage later if left idle
  s_fightWaitGap = false;
  s_fightHitSlot = 0;
  if (s_fightWinner == 1) s_fightHpRight = 0; else s_fightHpLeft = 0;
  s_face.fightSpeaker = 0;
  uint8_t winCh = (s_fightWinner == 1) ? s_face.fightLeft : s_face.fightRight;
  s_face.bannerText = String(rosterCharName((RosterChar)winCh)) + " WINS BY K.O.!";
  s_face.bannerUntilMs = now + 600000;
  s_face.fightSplashText = "";
  fightSyncFace();
  audioPlaySfxOnly(SFX_BELL);
}

static void startNewFight() {
  stopFight();
  RosterChar a = (RosterChar)s_face.fightLeft;
  RosterChar b = (RosterChar)s_face.fightRight;
  if (a == b) { a = CHAR_HOTHEAD; b = CHAR_CHILL; s_face.fightLeft = a; s_face.fightRight = b; }
  if (rosterFightCount(a, b) <= 0) {
    s_face.bannerText = "NO FIGHT CLIPS ON SD FOR THIS MATCHUP!";
    s_face.bannerUntilMs = millis() + 3500;
    return;
  }
  // Winner rule: Hothead always wins by K.O.; otherwise the winner is random.
  bool hotheadBout = (a == CHAR_HOTHEAD || b == CHAR_HOTHEAD);
  if (hotheadBout) s_fightWinner = (a == CHAR_HOTHEAD) ? 1 : 2;
  else             s_fightWinner = (esp_random() & 1) ? 1 : 2;
  fightPlanHp(s_fightWinner, hotheadBout);
  s_fightHpLeft = 100;
  s_fightHpRight = 100;
  s_face.fightHpLeft = 100;    // v1.6.6: reset display HP before the monotonic sync guard
  s_face.fightHpRight = 100;
  s_face.fightSmackSlot = 0;
  s_smackEver[0] = s_smackEver[1] = false;
  s_fightRound = 1;
  s_face.fightWinner = 0;
  fightBeginRound(1);
}

static void startFightMatchup(RosterChar a, RosterChar b) {
  if (a == b) b = (RosterChar)((a + 1) % CHAR_COUNT);
  s_face.prankBarOpen = false;
  s_face.fightLeft = a;
  s_face.fightRight = b;
  s_face.screen = UI_FIGHT;
  startNewFight();
}

// v1.6.6: SMACK LEFT / SMACK RIGHT - a real damage move (22 HP) during an active bout.
static void smackFightSlot(uint8_t slot) {
  if (slot != 1 && slot != 2) return;
  uint32_t now = millis();
  if (!s_fightActive || s_fightPhase == FIGHT_KO_DONE || s_fightPhase == FIGHT_IDLE) return;
  uint8_t si = slot - 1;
  if (s_smackEver[si] && (uint32_t)(now - s_smackLastMs[si]) < kSmackCooldownMs) return;
  s_smackEver[si] = true;
  s_smackLastMs[si] = now;

  RosterChar ch = (RosterChar)(slot == 1 ? s_face.fightLeft : s_face.fightRight);
  bool isHothead = (ch == CHAR_HOTHEAD);
  int floorHp = isHothead ? kSmackHotheadFloor : 0;
  int hp = (slot == 1) ? s_fightHpLeft : s_fightHpRight;
  int newHp = hp - (int)kSmackDamage;
  if (newHp < floorHp) newHp = floorHp;
  if (newHp > hp) newHp = hp;
  int dealt = hp - newHp;
  if (slot == 1) s_fightHpLeft = (uint8_t)newHp; else s_fightHpRight = (uint8_t)newHp;

  // Hit shake + red flash (existing defender hit effect) + SMACK!/-N burst
  s_fightHitSlot = slot;
  s_fightHitUntilMs = now + kFightHitMs;
  s_face.fightSmackSlot = slot;
  s_face.fightSmackDmg = (uint8_t)dealt;
  s_face.fightSmackStartMs = now;
  s_face.fightSmackUntilMs = now + kSmackFxMs;
  Serial.printf("[FIGHT] smack slot %u: %d -> %d HP\n", slot, hp, newHp);

  if (newHp <= 0 && !isHothead) {
    // Early K.O. by smack: the other fighter wins. Stop the current voice line and
    // go straight to the K.O. screen (bell + gold winner card + K.O.! stamp).
    s_fightWinner = (slot == 1) ? 2 : 1;
    audioStop();
    fightFinishKO();
    return;
  }
  fightSyncFace();
  // Audio safety: never cut off a fight voice line, round bell, or queued clip.
  if (!audioIsPlaying()) audioPlaySfxOnly(SFX_SPARK_HIT);
}

static void pokeFightSlot(uint8_t slot) {
  stopFight();
  s_face.fightSpeaker = slot;
  RosterChar ch = (RosterChar)(slot == 1 ? s_face.fightLeft : s_face.fightRight);
  if (ch == CHAR_HOTHEAD) {
    s_face.bannerText = "DON'T POKE ME IN A FIGHT!";
    s_face.bannerUntilMs = millis() + 3000;
    audioPlayCategory(CAT_POKE_FACE);
  } else if (ch == CHAR_CHILL) {
    playChillCat(SH_CHILL);
  } else if (ch == CHAR_HIPSTER) {
    playHipsterCat(DM_FACTCHECK);
  } else if (ch == CHAR_GRUMPY) {
    playGrumpyCat(MG_GROUCH);
  }
}

static void updateFight(uint32_t now) {
  (void)now;
  now = millis();   // fresh timestamp: callers may pass a stale value (unsigned underflow guard)
  if (s_face.screen != UI_FIGHT) {
    if (s_fightPhase != FIGHT_IDLE) stopFight();
    return;
  }
  // Expire hit shake
  if (s_fightHitSlot && (int32_t)(now - s_fightHitUntilMs) >= 0) {
    s_fightHitSlot = 0;
    s_face.fightHitSlot = 0;
  }
  // v1.6.6: expire smack burst
  if (s_face.fightSmackSlot && (int32_t)(now - s_face.fightSmackUntilMs) >= 0) {
    s_face.fightSmackSlot = 0;
  }
  if (!s_fightActive) return;

  switch (s_fightPhase) {
    case FIGHT_BELL_SPLASH: {
      bool splashDone = (int32_t)(now - (s_fightPhaseStartMs + kFightSplashMs)) >= 0;
      bool guardDone  = (int32_t)(now - (s_fightPhaseStartMs + kFightAudioGuardMs)) >= 0;
      if (splashDone && guardDone && !audioIsPlaying()) {
        s_face.fightSplashText = "";
        startFightTurn(0);
      }
      break;
    }
    case FIGHT_PLAYING_TURN: {
      if ((int32_t)(now - (s_fightTurnQueuedMs + kFightAudioGuardMs)) < 0) break;
      if (audioIsPlaying()) break;
      if (s_fightTurnIdx + 1 < s_curFight.turnCount) {
        s_fightPhase = FIGHT_TURN_GAP;
        s_fightGapUntilMs = now + kFightTurnGapMs;
        s_fightWaitGap = true;
      } else {
        // Round finished
        s_face.fightSpeaker = 0;
        uint8_t r = s_fightRound - 1;
        // Snap HP to the round plan (covers any slot that took no hits)
        s_fightHpLeft  = min(s_fightHpLeft,  s_fightHpPlan[r][0]);
        s_fightHpRight = min(s_fightHpRight, s_fightHpPlan[r][1]);
        if (s_fightRound < kFightTotalRounds) {
          fightSyncFace();
          fightBeginRound(s_fightRound + 1);
        } else {
          fightFinishKO();
        }
      }
      break;
    }
    case FIGHT_TURN_GAP: {
      if ((int32_t)(now - s_fightGapUntilMs) >= 0) {
        s_fightWaitGap = false;
        startFightTurn(s_fightTurnIdx + 1);
      }
      break;
    }
    default:
      break;
  }
}

static void triggerPrank(PrankType p) {
  uint32_t now = millis();
  s_face.prank = p;
  s_face.prankStartMs = now;
  s_face.prankUntilMs = now + facePrankDurationMs(p);
  if (p == PRANK_SPLAT) s_face.prankVariant = (s_splatToggle++) & 1;

  SfxType sfx = SFX_WATER;
  ClipCategory cat = CAT_TELL_OFF;
  float rageAdd = 16.0f;
  const char* banner = "";
  switch (p) {
    case PRANK_WATER:  sfx = SFX_WATER;  cat = CAT_TELL_OFF;  rageAdd = 16.0f; banner = "HEY! MY PLUGS!"; break;
    case PRANK_HORN:   sfx = SFX_HORN;   cat = CAT_NOISE;     rageAdd = 18.0f; banner = "MY EARS, ASSHOLE!"; break;
    case PRANK_WRENCH: sfx = SFX_WRENCH; cat = CAT_POKE_FACE; rageAdd = 17.0f; banner = "OW! WATCH THE CAP!"; break;
    case PRANK_SPLAT:  sfx = SFX_SPLAT;  cat = CAT_TELL_OFF;  rageAdd = 15.0f; banner = "GREAT, NOW I'M COVERED!"; break;
    case PRANK_CAP:    sfx = SFX_CAP;    cat = CAT_POKE_FACE; rageAdd = 14.0f; banner = "HANDS OFF THE HAT!"; break;
    default: return;
  }
  Serial.printf("[PRANK] %d triggered\n", (int)p);

  bool willMelt = (s_face.rage + rageAdd >= 99.5f) && (now > s_meltdownCooldownUntilMs);
  s_face.rage = constrain(s_face.rage + rageAdd, 0.0f, 100.0f);
  if (willMelt) {
    s_meltdownCooldownUntilMs = now + 14000;
    s_face.flashUntilMs = now + 4500;
    s_face.bannerText = "NUCLEAR MELTDOWN!!";
    s_face.bannerUntilMs = now + 4500;
    ClipEntry e;
    if (clipBankPickRandom(CAT_MELTDOWN, e)) audioPlaySfxThenFile(sfx, e.path, e.onSD);
    else audioPlaySfxAndCategory(sfx, cat);
    return;
  }
  s_face.bannerText = banner;
  s_face.bannerUntilMs = now + 2600;
  audioPlaySfxAndCategory(sfx, cat);
}

static void addRage(float delta) {
  s_face.rage = constrain(s_face.rage + delta, 0.0f, 100.0f);
  if (s_face.rage >= 99.5f && millis() > s_meltdownCooldownUntilMs) {
    s_meltdownCooldownUntilMs = millis() + 14000;
    s_face.flashUntilMs = millis() + 4500;
    s_face.bannerText = "NUCLEAR MELTDOWN!!";
    s_face.bannerUntilMs = millis() + 4500;
    audioPlayCategory(CAT_MELTDOWN);
  }
}

static void switchModeSwipe(bool swipeLeft) {
  // Cycle: UI_FACE <-> UI_WEATHER <-> UI_GAMES
  if (swipeLeft) {
    if (s_face.screen == UI_FACE)         s_face.screen = UI_WEATHER;
    else if (s_face.screen == UI_WEATHER) s_face.screen = UI_GAMES;
    else if (s_face.screen == UI_GAMES)   s_face.screen = UI_FACE;
  } else {
    if (s_face.screen == UI_FACE)         s_face.screen = UI_GAMES;
    else if (s_face.screen == UI_GAMES)   s_face.screen = UI_WEATHER;
    else if (s_face.screen == UI_WEATHER) s_face.screen = UI_FACE;
  }
}

void setup() {
  randomSeed(esp_random());
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== HOTHEAD 3.5 DESK PET v1.0.0 (3-Round Fights + Waveshare ESP32-Touch-LCD-3.5 + Screensaver + Screaming Alarm) ===");
  Serial.printf("PSRAM: %u bytes | Free Heap: %u bytes\n", ESP.getPsramSize(), ESP.getFreeHeap());

  g_spiMutex = xSemaphoreCreateMutex();

  // 1. Shared I2C Bus
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(400000);

  // 2. AXP2101 PMU
  initPMU();

  // 3. TCA9554 IO Expander: Reset LCD & Touch, Enable Audio PA
  s_tca.begin();
  s_tca.pinMode1(EXIO_LCD_RST, OUTPUT);
  s_tca.pinMode1(EXIO_TOUCH_RST, OUTPUT);
  s_tca.pinMode1(EXIO_AUDIO_PA_EN, OUTPUT);
  s_tca.write1(EXIO_LCD_RST, 1);
  s_tca.write1(EXIO_TOUCH_RST, 1);
  delay(15);
  s_tca.write1(EXIO_LCD_RST, 0);
  s_tca.write1(EXIO_TOUCH_RST, 0);
  delay(50);
  s_tca.write1(EXIO_LCD_RST, 1);
  s_tca.write1(EXIO_TOUCH_RST, 1);
  s_tca.write1(EXIO_AUDIO_PA_EN, 1); // Speaker power amp ON!
  delay(300); // Full 300 ms FT6336 boot settle time

  // 3b. Configure FT6336 Touch Controller (Active mode, sensitive threshold, 60 Hz scan)
  initFT6336();

  // 4. Deselect both SPI2 CS pins before init
  pinMode(PIN_LCD_CS, OUTPUT); digitalWrite(PIN_LCD_CS, HIGH);
  pinMode(PIN_SD_CS, OUTPUT);  digitalWrite(PIN_SD_CS, HIGH);

  // 5. Load NVS Config
  configLoad();

  // 6. Mount LittleFS (baked-in voice clips) & Optional MicroSD
  g_littleFsMounted = LittleFS.begin(false, "/littlefs", 10, "spiffs");
  Serial.printf("[FS] LittleFS: %s\n", g_littleFsMounted ? "MOUNTED" : "NOT FOUND");

  SPI.begin(PIN_SPI_SCLK, PIN_SPI_MISO, PIN_SPI_MOSI);
  if (SD.begin(PIN_SD_CS, SPI, 20000000)) {
    g_sdMounted = true;
    Serial.printf("[FS] MicroSD mounted (%llu MB)\n", SD.cardSize() / (1024ULL * 1024ULL));
    configLoadFromSD();
  } else {
    Serial.println("[FS] No MicroSD card (running 100% from internal 16MB Flash)");
  }

  // 6b. Start Wi-Fi & Web Portal early while internal DRAM is plentiful (before SD clip indexing)
  webPortalInit();

  // 7. Index voice clips
  clipBankInit();
  chillPackInit();

  // 8. Display ST7796S (IPS = true) + PWM Backlight
  s_bus = new Arduino_HWSPI(PIN_LCD_DC, PIN_LCD_CS, PIN_SPI_SCLK, PIN_SPI_MOSI, PIN_SPI_MISO, &SPI, true);
  s_gfx = new Arduino_ST7796(s_bus, GFX_NOT_DEFINED, g_cfg.flipScreen ? 3 : 1, true /* IPS */);
  bool lcdOk = s_gfx->begin(40000000);
  s_gfx->fillScreen(RGB565_BLACK);

  bool blOk = ledcAttach(PIN_LCD_BL, 5000, 8);
  if (blOk) {
    applyBacklight();
  } else {
    pinMode(PIN_LCD_BL, OUTPUT);
    digitalWrite(PIN_LCD_BL, HIGH);
  }
  Serial.printf("[LCD] ST7796 begin=%d, BL_ledc=%d (bright=%u%%)\n", lcdOk ? 1 : 0, blOk ? 1 : 0, g_cfg.brightness);

  faceInit(s_gfx);
  screensaverInit(s_gfx, faceGetCanvas());
  s_blCurrent = g_cfg.brightness;
  s_lastActivityMs = millis();

  // 9. Audio Engine (ES8311 + I2S0 16kHz full-duplex on Core 0)
  audioInit();
  audioSetVolume(g_cfg.volume);

  // 10. PCF85063 RTC + Weather + AI Talk-Back
  clockWeatherInit();
  Serial.printf("[MEM] Free internal heap: %u B | PSRAM: %u B\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

  // Initial Face State
  s_face = {};
  s_face.rage = 28.0f;
  s_face.chill = 84.0f;
  s_face.chillReady = chillPackReady();
  s_face.hipsterReady    = hipsterPackReady();
  s_face.grumpyReady   = grumpyPackReady();
  s_face.snark        = 68.0f;
  s_face.grumpMeter     = 78.0f;
  s_face.fightLeft   = CHAR_HOTHEAD;
  s_face.fightRight  = CHAR_CHILL;
  s_face.rosterPickMode = 0;
  s_face.rosterFirstFighter = CHAR_HOTHEAD;
  s_face.batteryPct = -1;
  s_face.sdReady = g_sdMounted;
  if (s_pmuReady) {
    s_vbusStable = s_pmu.isVbusIn();
    s_vbusPending = s_vbusStable;
    s_vbusInit = true;
    s_face.usbPlugged = s_vbusStable;
    s_face.charging   = s_pmu.isCharging();
    s_face.batteryPct = s_pmu.isBatteryConnect() ? s_pmu.getBatteryPercent() : -1;
  }
  pinMode(PIN_BTN_BOOT, INPUT_PULLUP);
  s_face.screen = g_cfg.touchCalValid ? UI_FACE : UI_CALIBRATE;

  clockWeatherGetClock(s_face.clock);
  clockWeatherGetWeather(s_face.weather);
  faceRender(s_face);
  delay(350);
  audioPlayCategory(CAT_BOOT);
}

static void handleFaceContentTap(int16_t tx, int16_t ty, uint32_t now) {
  FaceHitZone hit = faceHitTest(tx, ty, s_face.prankBarOpen);
  bool busyTalking = s_holdingTalk || s_face.recording;
  switch (hit) {
    case HIT_EYE_LEFT:
    case HIT_EYE_RIGHT:
      s_face.eyePokeUntilMs = now + 750;
      addRage(14.0f);
      if (s_face.rage < 99.5f) audioPlayCategory(CAT_POKE_EYE);
      break;
    case HIT_FACE:
      addRage(10.0f);
      if (s_face.rage < 99.5f) audioPlayCategory(CAT_POKE_FACE);
      break;
    case HIT_CAP:
      if (!busyTalking) triggerPrank(PRANK_CAP);
      break;
    default:
      break;
  }
}


// ---------------------------------------------------------------------------
// v1.6.4 Screaming Insult Alarm
// ---------------------------------------------------------------------------
static bool     s_alarmRinging = false;
static uint8_t  s_alarmSavedVol = 82;
static uint8_t  s_alarmCharNow = CHAR_HOTHEAD;
static uint16_t s_alarmClipCount = 0;
static bool     s_alarmInGap = false;
static uint32_t s_alarmGapUntilMs = 0;
static uint32_t s_alarmClipQueuedMs = 0;
static uint32_t s_alarmStartedMs = 0;
static bool     s_alarmSnoozePending = false;
static uint32_t s_alarmSnoozeUntilMs = 0;
static int32_t  s_alarmLastFiredKey = -1;   // yday*1440 + hour*60 + min
static uint32_t s_alarmCheckMs = 0;
static uint32_t s_alarmBannerMs = 0;
static bool     s_alarmTouchGuard = false;  // ignore a finger that was already down when the alarm started
static UiScreen s_alarmPrevScreen = UI_FACE;
static float    s_alarmPrevRage = 28.0f;
static volatile int8_t s_alarmTestReq = -1;
static volatile bool   s_alarmStopReq = false;
static const uint32_t  kAlarmMaxRingMs = 10UL * 60UL * 1000UL;

void hotheadQueueAlarmTest(int ch) { s_alarmTestReq = (int8_t)constrain(ch, 0, 4); }
void hotheadQueueAlarmStop()       { s_alarmStopReq = true; }

static void alarmFormatTime(char* out, size_t n) {
  time_t tt = time(nullptr);
  struct tm lt = {};
  localtime_r(&tt, &lt);
  if (tt < 1700000000 || lt.tm_year + 1900 < 2025) { out[0] = 0; return; }
  int h12 = lt.tm_hour % 12; if (h12 == 0) h12 = 12;
  snprintf(out, n, "%d:%02d %s", h12, lt.tm_min, lt.tm_hour >= 12 ? "PM" : "AM");
}

// Picks and plays the next angry clip for the screaming character.
static void alarmPlayClip(bool withHorn) {
  uint32_t now = millis();
  String path, cap;
  bool onSD = true;
  bool got = false;
  uint8_t ch = s_alarmCharNow;
  if (ch == CHAR_CHILL && chillPackReady()) {
    // Chill has no angry category; his horn/wrench prank reactions are his most annoyed clips
    got = chillPickClip((s_alarmClipCount & 1) ? SH_PRANK_WRENCH : SH_PRANK_HORN, path, cap);
  } else if (ch == CHAR_HIPSTER && hipsterPackReady()) {
    got = hipsterPickClip((s_alarmClipCount & 1) ? DM_FACTCHECK : DM_HOTTAKE, path, cap);
  } else if (ch == CHAR_GRUMPY && grumpyPackReady()) {
    got = grumpyPickClip((s_alarmClipCount & 1) ? MG_GROUCH : MG_RANT, path, cap);
  }
  if (!got) {
    ClipEntry e;
    ClipCategory cat = (s_alarmClipCount & 1) ? CAT_TELL_OFF : CAT_ROAST;
    if (!clipBankPickRandom(cat, e)) clipBankPickRandom(CAT_ROAST, e);
    if (e.path.length() > 0) { path = e.path; onSD = e.onSD; got = true; cap = ""; }
  }
  s_alarmClipCount++;
  if (got) {
    if (withHorn) audioPlaySfxThenFile(SFX_HORN, path, onSD);
    else          audioPlayFile(path, onSD);
  } else if (withHorn) {
    audioPlaySfxOnly(SFX_HORN);
  }
  s_face.bannerText = cap.length() ? cap : String("WAKE UP! GET OUT OF BED!");
  s_face.bannerUntilMs = now + 12000;
  s_alarmClipQueuedMs = millis();
  s_alarmInGap = false;
}

static void alarmStart(uint8_t charSel, int16_t tx, int16_t ty) {
  uint32_t now = millis();
  (void)tx; (void)ty;
  if (s_alarmRinging) { audioStop(); }
  else {
    s_alarmSavedVol = g_cfg.volume;
    s_alarmPrevScreen = s_face.screen;
    s_alarmPrevRage = s_face.rage;
  }
  ssWake();
  stopFight();
  s_face.prankBarOpen = false;
  s_face.prank = PRANK_NONE;
  s_holdingTalk = false;
  s_face.recording = false;

  uint8_t ch = charSel;
  if (ch == 4) ch = (uint8_t)(esp_random() % 4);
  if (ch > 3) ch = CHAR_HOTHEAD;
  if (!g_sdMounted) ch = CHAR_HOTHEAD;
  if (ch == CHAR_CHILL && !chillPackReady()) ch = CHAR_HOTHEAD;
  if (ch == CHAR_HIPSTER && !hipsterPackReady())       ch = CHAR_HOTHEAD;
  if (ch == CHAR_GRUMPY && !grumpyPackReady())     ch = CHAR_HOTHEAD;
  s_alarmCharNow = ch;

  switch (ch) {
    case CHAR_CHILL: s_face.screen = UI_CHILL; break;
    case CHAR_HIPSTER:    s_face.screen = UI_HIPSTER;    break;
    case CHAR_GRUMPY:   s_face.screen = UI_GRUMPY;   break;
    default:          s_face.screen = UI_FACE;   break;
  }
  s_face.rage = 100.0f;
  s_face.flashUntilMs = now + 1500;

  audioSetVolume(85);   // v1.6.5: 100 clipped the small speaker (CB-radio sound)
  setBacklightPct(100);
  s_blTarget = 100;

  s_alarmRinging = true;
  s_alarmSnoozePending = false;
  s_alarmClipCount = 0;
  s_alarmStartedMs = now;
  s_alarmBannerMs = now;
  s_alarmTouchGuard = pollTouchDebounced(now, tx, ty);
  s_lastActivityMs = now;

  char tbuf[16];
  alarmFormatTime(tbuf, sizeof(tbuf));
  faceSetAlarmOverlay(true, tbuf, false);
  Serial.printf("[ALARM] RING! char=%u vol saved=%u\n", (unsigned)ch, (unsigned)s_alarmSavedVol);
  alarmPlayClip(true);
}

static void alarmRestoreAudioVideo() {
  audioStop();
  audioSetVolume(s_alarmSavedVol);   // audioSetVolume also writes g_cfg.volume, so restore the saved value
  setBacklightPct(g_cfg.brightness);
  s_blTarget = g_cfg.brightness;
  s_alarmRinging = false;
  s_alarmInGap = false;
  faceSetAlarmOverlay(false, nullptr, false);
  s_face.rage = s_alarmPrevRage;
  s_face.flashUntilMs = 0;
  if (s_alarmPrevScreen == UI_CALIBRATE) s_face.screen = UI_CALIBRATE;
  s_lastActivityMs = millis();
}

static void alarmDismiss(const char* why) {
  if (!s_alarmRinging) return;
  alarmRestoreAudioVideo();
  s_alarmSnoozePending = false;
  s_face.bannerText = "FINE. I'M UP.";
  s_face.bannerUntilMs = millis() + 2000;
  Serial.printf("[ALARM] dismissed (%s)\n", why);
}

static void alarmSnooze() {
  if (!s_alarmRinging) return;
  alarmRestoreAudioVideo();
  s_alarmSnoozePending = true;
  s_alarmSnoozeUntilMs = millis() + 5UL * 60UL * 1000UL;
  faceSetAlarmOverlay(false, nullptr, true);
  Serial.println("[ALARM] snoozed 5 min");
}

// Called once per loop with the current debounced touch state.
static void alarmHandleTouch(bool touching, int16_t tx, int16_t ty, uint32_t now) {
  if (!touching) { s_alarmTouchGuard = false; s_wasTouching = false; return; }
  s_lastActivityMs = now;
  if (s_alarmTouchGuard) { s_wasTouching = true; return; }
  if (!s_wasTouching && (now - s_lastTapMs > 150)) {
    s_lastTapMs = now;
    if (ty >= 240 && ty <= 315) {
      if (tx < 240) alarmDismiss("SHUT UP button");
      else          alarmSnooze();
    }
    // every other tap is swallowed while the alarm rings
  }
  s_wasTouching = true;
}

static void alarmLoop(uint32_t now) {
  // Web portal requests
  if (s_alarmStopReq) {
    s_alarmStopReq = false;
    if (s_alarmRinging) alarmDismiss("web STOP ALARM");
    s_alarmSnoozePending = false;
  }
  if (s_alarmTestReq >= 0) {
    int8_t c = s_alarmTestReq;
    s_alarmTestReq = -1;
    int16_t tx = 0, ty = 0;
    alarmStart((uint8_t)c, tx, ty);
  }

  // Scheduled trigger + snooze re-fire (checked about once a second)
  if (!s_alarmRinging && (s_alarmCheckMs == 0 || now - s_alarmCheckMs >= 500)) {
    s_alarmCheckMs = now;
    if (s_alarmSnoozePending && (int32_t)(now - s_alarmSnoozeUntilMs) >= 0) {
      s_alarmSnoozePending = false;
      int16_t tx = 0, ty = 0;
      alarmStart(g_cfg.alarmChar, tx, ty);
    } else if (g_cfg.alarmEnabled) {
      time_t tt = time(nullptr);
      struct tm lt = {};
      localtime_r(&tt, &lt);
      if (tt > 1700000000 && lt.tm_year + 1900 >= 2025 &&
          lt.tm_hour == g_cfg.alarmHour && lt.tm_min == g_cfg.alarmMin) {
        int32_t key = (int32_t)lt.tm_yday * 1440 + lt.tm_hour * 60 + lt.tm_min;
        if (key != s_alarmLastFiredKey && !s_alarmSnoozePending) {
          s_alarmLastFiredKey = key;
          int16_t tx = 0, ty = 0;
          alarmStart(g_cfg.alarmChar, tx, ty);
        }
      }
    }
  }
  if (!s_alarmRinging) return;
  now = millis();  // refresh after webPortalLoop() / alarmStart() so (now - s_alarmStartedMs) can never underflow

  // Safety cap
  if ((int32_t)(now - s_alarmStartedMs) >= (int32_t)kAlarmMaxRingMs) {
    alarmDismiss("10 min safety cap");
    return;
  }

  // Keep the angry banner alive and refresh the clock in the top banner
  if ((int32_t)(now - s_alarmBannerMs) >= 1000) {
    s_alarmBannerMs = now;
    char tbuf[16];
    alarmFormatTime(tbuf, sizeof(tbuf));
    faceSetAlarmOverlay(true, tbuf, false);
    s_face.rage = 100.0f;
    if (s_face.bannerText.length() == 0 || now >= s_face.bannerUntilMs) {
      s_face.bannerText = "WAKE UP! GET OUT OF BED!";
      s_face.bannerUntilMs = now + 5000;
    }
  }
  // Keep the chosen character on screen
  UiScreen want = UI_FACE;
  if (s_alarmCharNow == CHAR_CHILL) want = UI_CHILL;
  else if (s_alarmCharNow == CHAR_HIPSTER) want = UI_HIPSTER;
  else if (s_alarmCharNow == CHAR_GRUMPY) want = UI_GRUMPY;
  if (s_face.screen != want) s_face.screen = want;

  // Chain clips: 400 ms gap, air horn every 3rd clip
  if (!s_alarmInGap) {
    if ((millis() - s_alarmClipQueuedMs) >= 1200 && !audioIsPlaying()) {
      s_alarmInGap = true;
      s_alarmGapUntilMs = millis() + 400;
    }
  } else if ((int32_t)(now - s_alarmGapUntilMs) >= 0) {
    bool horn = (s_alarmClipCount % 3) == 2;  // clips 3, 6, 9... (clip 1 already had the horn)
    alarmPlayClip(horn);
  }
}

void loop() {
  uint32_t now = millis();
  webPortalLoop();
  if (webPortalIsOtaActive()) return;

  // 0. Side BOOT button (hold 1.5s to recalibrate touch anytime)
  if (digitalRead(PIN_BTN_BOOT) == LOW) {
    if (s_bootBtnDownMs == 0) s_bootBtnDownMs = now;
    else if (now - s_bootBtnDownMs > 1500 && s_face.screen != UI_CALIBRATE) {
      s_face.screen = UI_CALIBRATE;
      s_face.calStep = 0;
      s_wasTouching = true;
    }
  } else {
    s_bootBtnDownMs = 0;
  }

  // v1.6.4: an alarm must be able to ring (and be dismissed) even on the touch-calibration screen
  alarmLoop(now);
  if (s_face.screen == UI_CALIBRATE && s_alarmRinging) {
    int16_t atx = 0, aty = 0;
    bool atouch = pollTouchDebounced(now, atx, aty);
    alarmHandleTouch(atouch, atx, aty, now);
    if (now - s_lastFrameMs >= 33) {
      s_lastFrameMs = now;
      faceRender(s_face);
    }
    return;
  }

  // 1. Poll Touch (Calibration mode uses raw FT6336 coords directly at 60 Hz)
  if (s_face.screen == UI_CALIBRATE) {
    if (now - s_lastTouchPollMs >= 16) {
      s_lastTouchPollMs = now;
      int16_t rx = 0, ry = 0;
      int st = readFT6336RawStatus(rx, ry);
      bool rawTouching = (st == 1);
      if (rawTouching && !s_wasTouching && (now - s_lastTapMs > 280)) {
        s_lastTapMs = now;
        s_calRawX[s_face.calStep] = rx;
        s_calRawY[s_face.calStep] = ry;
        Serial.printf("[CAL] Step %u raw=(%d,%d)\n", s_face.calStep + 1, rx, ry);
        s_face.calStep++;
        if (s_face.calStep >= 4) {
          int32_t hdx = abs(s_calRawX[1] - s_calRawX[0]) + abs(s_calRawX[2] - s_calRawX[3]);
          int32_t hdy = abs(s_calRawY[1] - s_calRawY[0]) + abs(s_calRawY[2] - s_calRawY[3]);
          bool swapXY = (hdy > hdx);
          int16_t u[4], v[4];
          for (int i = 0; i < 4; i++) {
            u[i] = swapXY ? s_calRawY[i] : s_calRawX[i];
            v[i] = swapXY ? s_calRawX[i] : s_calRawY[i];
          }
          int16_t x0 = (u[0] + u[3]) / 2;
          int16_t x1 = (u[1] + u[2]) / 2;
          int16_t y0 = (v[0] + v[1]) / 2;
          int16_t y1 = (v[2] + v[3]) / 2;
          if (abs(x1 - x0) > 40 && abs(y1 - y0) > 40) {
            g_cfg.touchCalValid = true;
            g_cfg.tcSwapXY = swapXY;
            g_cfg.tcX0 = x0; g_cfg.tcX1 = x1;
            g_cfg.tcY0 = y0; g_cfg.tcY1 = y1;
            configSave();
            Serial.printf("[CAL] Saved! swap=%d X:%d..%d Y:%d..%d\n", swapXY ? 1 : 0, x0, x1, y0, y1);
            s_face.screen = UI_FACE;
            s_face.bannerText = "TOUCH CALIBRATED!";
            s_face.bannerUntilMs = now + 2500;
          } else {
            Serial.println("[CAL] Span too small, restarting...");
            s_face.calStep = 0;
          }
        }
      }
      if (st >= 0) s_wasTouching = rawTouching;
    }
    if (now - s_lastFrameMs >= 33) {
      s_lastFrameMs = now;
      faceRender(s_face);
    }
    return;
  }

  int16_t tx = 0, ty = 0;
  bool touching = pollTouchDebounced(now, tx, ty);

  // v1.6.3 screensaver wake / touch absorb
  if (touching) s_lastActivityMs = now;
  if (screensaverIsActive() && touching) {
    ssWake();
    s_ssAbsorbTouch = true;
  }
  if (s_ssAbsorbTouch) {
    if (!touching) s_ssAbsorbTouch = false;
    s_wasTouching = touching;
    touching = false;
  }

  // v1.6.4 alarm: run engine before touch routing so a ringing alarm owns every tap
  if (s_alarmRinging) {
    alarmHandleTouch(touching, tx, ty, now);
    touching = false;
  }

  if (touching) {
    // Track eyes toward finger on face screen
    if (s_face.screen == UI_FACE && ty < 254) {
      s_face.lookTargetX = constrain((tx - 240.0f) / 160.0f, -1.0f, 1.0f);
      s_face.lookTargetY = constrain((ty - 148.0f) / 100.0f, -1.0f, 1.0f);
      s_lastLookMs = now;
    }

    uint32_t tapLockout = (s_face.screen == UI_GAME_SPARK) ? 40 : 150;
    if (!s_wasTouching && (now - s_lastTapMs > tapLockout)) {
      s_lastTapMs = now;
      s_touchDownX = tx;
      s_touchDownY = ty;
      s_downHandled = false;

      // Visual tap ripple at touch point
      s_face.tapX = tx;
      s_face.tapY = ty;
      s_face.tapUntilMs = now + 180;

      if (s_face.screen == UI_SETTINGS) {
        s_downHandled = true;
        if (tx >= 370 && ty <= 42) {
          s_face.screen = UI_FACE;
        } else {
          bool flipChanged = false, resetRage = false, startCal = false;
          if (settingsHandleTap(tx, ty, flipChanged, resetRage, startCal)) {
            applyBacklight();
            if (startCal) {
              s_face.screen = UI_CALIBRATE;
              s_face.calStep = 0;
              s_wasTouching = true;
            }
            if (flipChanged) {
              if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
              s_gfx->setRotation(g_cfg.flipScreen ? 3 : 1);
              if (g_spiMutex) xSemaphoreGive(g_spiMutex);
              if (g_cfg.touchCalValid) {
                int16_t tmp = g_cfg.tcX0; g_cfg.tcX0 = g_cfg.tcX1; g_cfg.tcX1 = tmp;
                tmp = g_cfg.tcY0; g_cfg.tcY0 = g_cfg.tcY1; g_cfg.tcY1 = tmp;
                configSave();
              }
            }
            if (resetRage) {
              s_face.rage = 10.0f;
              s_face.bannerText = "CHILLIN' OUT... FOR NOW.";
              s_face.bannerUntilMs = now + 2200;
            }
          }
        }
      } else if (s_face.screen == UI_GAME_SPARK) {
        s_downHandled = true;
        int res = sparkGameHandleTap(tx, ty, now);
        if (res == 1) s_face.screen = UI_GAMES;
        else if (res == 2) s_face.screen = UI_FACE;
      } else if (s_face.screen == UI_GAME_BLACKJACK) {
        s_downHandled = true;
        if (bjGameHandleTap(tx, ty) == 1) s_face.screen = UI_GAMES;
      } else if (s_face.screen == UI_WEATHER) {
        if (ty >= 254) {
          s_downHandled = true;
          if (tx < 162) s_face.screen = UI_FACE;
          else if (tx < 320) clockWeatherRequestRefresh();
          else s_face.screen = UI_GAMES;
        }
        // Content taps (Hothead heckle) handled on finger-up so horizontal swipe works cleanly
      } else if (s_face.screen == UI_GAMES) {
        s_downHandled = true;
        if (tx >= 370 && ty <= 42) {
          s_face.screen = UI_FACE;
        } else if (ty >= 254) {
          if (tx < 240) s_face.screen = UI_FACE;
          else          s_face.screen = UI_WEATHER;
        } else if (ty >= 42) {
          if (tx < 240) {
            sparkGameStart();
            s_face.screen = UI_GAME_SPARK;
          } else {
            bjGameInit();
            s_face.screen = UI_GAME_BLACKJACK;
          }
        }
      } else if (s_face.screen == UI_ROSTER) {
        s_downHandled = true;
        if (ty >= 254) {
          if (tx < 162) {
            s_face.rosterPickMode = 0;
          } else if (tx < 320) {
            s_face.rosterPickMode = 1;
          } else {
            s_face.rosterPickMode = 0;
            s_face.screen = UI_FACE;
          }
        } else if (ty >= 48 && ty < 250) {
          int col = (tx < 240) ? 0 : 1;
          int row = (ty < 148) ? 0 : 1;
          RosterChar picked = (RosterChar)(row * 2 + col);
          if (s_face.rosterPickMode == 0) {
            enterSoloChar(picked, true);
          } else if (s_face.rosterPickMode == 1) {
            s_face.rosterFirstFighter = picked;
            s_face.rosterPickMode = 2;
          } else {
            if (picked != (RosterChar)s_face.rosterFirstFighter) {
              s_face.rosterPickMode = 0;
              startFightMatchup((RosterChar)s_face.rosterFirstFighter, picked);
            }
          }
        }
      } else if (s_face.screen == UI_CHILL) {
        bool busyTalking = s_holdingTalk || s_face.recording;
        if (ty <= 40) {
          s_downHandled = true;
          if (tx >= 190 && tx <= 272) {   // v1.6.5 ROSTER pill 194..270
            s_face.prankBarOpen = false;
            s_face.rosterPickMode = 0;
            s_face.screen = UI_ROSTER;
          } else if (tx >= 273 && tx <= 360) {   // v1.6.5 FIGHT pill 278..356
            s_face.prankBarOpen = false;
            s_face.rosterPickMode = 1;
            s_face.screen = UI_ROSTER;
          }
          // v1.6.5: WX / GAME top pills removed (weather + games still reachable by swipe)
        } else if (ty >= 254) {
          s_downHandled = true;
          if (s_face.prankBarOpen) {
            int idx = constrain((tx - 4) / 79, 0, 5);
            if (!busyTalking) {
              switch (idx) {
                case 0: triggerChillPrank(PRANK_WATER);  break;
                case 1: triggerChillPrank(PRANK_HORN);   break;
                case 2: triggerChillPrank(PRANK_WRENCH); break;
                case 3: triggerChillPrank(PRANK_SPLAT);  break;
                case 4: triggerChillPrank(PRANK_CAP);    break;
                case 5: s_face.prankBarOpen = false;      break;
              }
            }
          } else {
            int idx = constrain((tx - 4) / 95, 0, 4);
            switch (idx) {
              case 0: playChillCat(SH_CHILL);    break;
              case 1: playChillCat(SH_MUNCHIES); break;
              case 2: s_face.prankBarOpen = true; break;
              case 3:
                playChillCat(SH_TALK_REPLY); // v1.6.3: AI chat removed, local clip only
                break;
              case 4: s_face.screen = UI_SETTINGS; break;
            }
          }
        } else {
          s_downHandled = true;
          if (!busyTalking) {
            if (ty < 105) triggerChillPrank(PRANK_CAP);
            else          playChillCat(SH_CHILL);
          }
        }
      } else if (s_face.screen == UI_HIPSTER) {
        s_downHandled = true;
        if (ty <= 40) {
          if (tx >= 190 && tx <= 272) {   // v1.6.5 ROSTER pill 194..270
            s_face.prankBarOpen = false;
            s_face.rosterPickMode = 0;
            s_face.screen = UI_ROSTER;
          } else if (tx >= 273 && tx <= 360) {   // v1.6.5 FIGHT pill 278..356
            startFightMatchup(CHAR_HIPSTER, CHAR_GRUMPY);
          }
          // v1.6.5: WX / GAME top pills removed (weather + games still reachable by swipe)
        } else if (ty >= 254) {
          if (s_face.prankBarOpen) {
            int idx = constrain((tx - 4) / 79, 0, 5);
            switch (idx) {
              case 0: triggerHipsterPrank(PRANK_WATER);  break;
              case 1: triggerHipsterPrank(PRANK_HORN);   break;
              case 2: triggerHipsterPrank(PRANK_WRENCH); break;
              case 3: triggerHipsterPrank(PRANK_SPLAT);  break;
              case 4: triggerHipsterPrank(PRANK_CAP);    break;
              case 5: s_face.prankBarOpen = false;   break;
            }
          } else {
            int idx = constrain((tx - 4) / 95, 0, 4);
            switch (idx) {
              case 0: playHipsterCat(DM_HOTTAKE);   break;
              case 1: playHipsterCat(DM_FACTCHECK); break;
              case 2: s_face.prankBarOpen = true; break;
              case 3: s_face.rosterPickMode = 0; s_face.screen = UI_ROSTER; break;
              case 4: s_face.screen = UI_SETTINGS; break;
            }
          }
        } else {
          if (ty < 105) triggerHipsterPrank(PRANK_CAP);
          else          playHipsterCat(DM_HOTTAKE);
        }
      } else if (s_face.screen == UI_GRUMPY) {
        s_downHandled = true;
        if (ty <= 40) {
          if (tx >= 190 && tx <= 272) {   // v1.6.5 ROSTER pill 194..270
            s_face.prankBarOpen = false;
            s_face.rosterPickMode = 0;
            s_face.screen = UI_ROSTER;
          } else if (tx >= 273 && tx <= 360) {   // v1.6.5 FIGHT pill 278..356
            startFightMatchup(CHAR_HIPSTER, CHAR_GRUMPY);
          }
          // v1.6.5: WX / GAME top pills removed (weather + games still reachable by swipe)
        } else if (ty >= 254) {
          if (s_face.prankBarOpen) {
            int idx = constrain((tx - 4) / 79, 0, 5);
            switch (idx) {
              case 0: triggerGrumpyPrank(PRANK_WATER);  break;
              case 1: triggerGrumpyPrank(PRANK_HORN);   break;
              case 2: triggerGrumpyPrank(PRANK_WRENCH); break;
              case 3: triggerGrumpyPrank(PRANK_SPLAT);  break;
              case 4: triggerGrumpyPrank(PRANK_CAP);    break;
              case 5: s_face.prankBarOpen = false;    break;
            }
          } else {
            int idx = constrain((tx - 4) / 95, 0, 4);
            switch (idx) {
              case 0: playGrumpyCat(MG_RANT);    break;
              case 1: playGrumpyCat(MG_GROUCH); break;
              case 2: s_face.prankBarOpen = true; break;
              case 3: s_face.rosterPickMode = 0; s_face.screen = UI_ROSTER; break;
              case 4: s_face.screen = UI_SETTINGS; break;
            }
          }
        } else {
          if (ty < 105) triggerGrumpyPrank(PRANK_CAP);
          else          playGrumpyCat(MG_RANT);
        }
      } else if (s_face.screen == UI_FIGHT) {
        s_downHandled = true;
        if (ty >= 254) {
          int idx = constrain((tx - 6) / 118, 0, 3);
          if (idx == 0) {
            startNewFight();
          } else if (idx == 1) {
            stopFight();
            s_face.rosterPickMode = 1;
            s_face.screen = UI_ROSTER;
          } else if (idx == 2) {
            smackFightSlot(1);   // v1.6.6 SMACK LEFT (ignored on the K.O. screen / when idle)
          } else {
            smackFightSlot(2);   // v1.6.6 SMACK RIGHT
          }
        } else if (ty > 40) {
          // v1.6.5: keep the K.O. screen up until FIGHT AGAIN or PICK FIGHTERS
          if (s_fightPhase != FIGHT_KO_DONE) {
            if (tx < 240) pokeFightSlot(1);
            else          pokeFightSlot(2);
          }
        }
      } else if (s_face.screen == UI_FACE) {
        FaceHitZone hit = faceHitTest(tx, ty, s_face.prankBarOpen);
        bool busyTalking = s_holdingTalk || s_face.recording;
        if (ty <= 40 || ty >= 254) {
          s_downHandled = true;
          switch (hit) {
            case HIT_TOP_SWAP:
              stopFight();
              s_face.prankBarOpen = false;
              s_face.rosterPickMode = 0;
              s_face.screen = UI_ROSTER;
              break;
            case HIT_TOP_FIGHT:
              stopFight();
              s_face.prankBarOpen = false;
              s_face.rosterPickMode = 1;
              s_face.screen = UI_ROSTER;
              break;
            case HIT_BTN_ROAST:
              addRage(12.0f);
              if (s_face.rage < 99.5f) audioPlayCategory(CAT_ROAST);
              break;
            case HIT_BTN_TELL_OFF:
              addRage(12.0f);
              if (s_face.rage < 99.5f) audioPlayCategory(CAT_TELL_OFF);
              break;
            case HIT_BTN_HOLD_TALK:
              // v1.6.3: cloud Hold-to-Talk AI removed -> button plays a local roast
              addRage(12.0f);
              if (s_face.rage < 99.5f) audioPlayCategory(CAT_ROAST);
              break;
            case HIT_BTN_SETTINGS: s_face.screen = UI_SETTINGS; break;
            case HIT_BTN_PRANKS:   s_face.prankBarOpen = true;  break;
            case HIT_PRANK_BACK:   s_face.prankBarOpen = false; break;
            case HIT_PRANK_WATER:  if (!busyTalking) triggerPrank(PRANK_WATER);  break;
            case HIT_PRANK_HORN:   if (!busyTalking) triggerPrank(PRANK_HORN);   break;
            case HIT_PRANK_WRENCH: if (!busyTalking) triggerPrank(PRANK_WRENCH); break;
            case HIT_PRANK_SPLAT:  if (!busyTalking) triggerPrank(PRANK_SPLAT);  break;
            case HIT_PRANK_CAP:    if (!busyTalking) triggerPrank(PRANK_CAP);    break;
            default: break;
          }
        }
      }
    }
  } else {
    // Finger lifted
    if (s_holdingTalk) {
      s_holdingTalk = false;
      s_face.recording = false;
      audioStopRecording();
    } else if (s_wasTouching && !s_downHandled) {
      int16_t dx = s_lastTx - s_touchDownX;
      int16_t dy = s_lastTy - s_touchDownY;
      bool isSwipe = (s_touchDownY < 254) && (abs(dx) >= 65) && (abs(dx) > (int)(abs(dy) * 1.8f));
      if (isSwipe && (s_face.screen == UI_FACE || s_face.screen == UI_WEATHER || s_face.screen == UI_GAMES)) {
        switchModeSwipe(dx < 0);
      } else {
        // Regular content tap
        if (s_face.screen == UI_FACE) {
          handleFaceContentTap(s_touchDownX, s_touchDownY, now);
        } else if (s_face.screen == UI_WEATHER) {
          // Tap mini Hothead on right -> heckle the weather + bark a clip
          if (s_touchDownX >= 290 && s_touchDownY >= 40 && s_touchDownY < 254) {
            clockWeatherNextHeckle();
            audioPlayCategory(CAT_ROAST);
          }
        } else if (s_face.screen == UI_GAMES) {
          if (s_touchDownY >= 48 && s_touchDownY <= 246) {
            if (s_touchDownX >= 16 && s_touchDownX <= 232) {
              sparkGameStart();
              s_face.screen = UI_GAME_SPARK;
            } else if (s_touchDownX >= 248 && s_touchDownX <= 464) {
              bjGameInit();
              s_face.screen = UI_GAME_BLACKJACK;
            }
          }
        }
      }
    }
  }
  s_wasTouching = touching;

  // Auto-submit if 6s max recording reached while still holding
  if (s_holdingTalk && !audioIsRecording()) {
    s_holdingTalk = false;
    s_face.recording = false;
  }

  // 1b. Remote prank from the web portal (targets whichever character is currently on screen)
  if (s_remotePrank >= 0) {
    int8_t rp = s_remotePrank;
    s_remotePrank = -1;
    if (s_alarmRinging) rp = -1;
    if (rp >= 0 && !s_holdingTalk && !s_face.recording && s_face.screen != UI_CALIBRATE) {
      if (s_face.screen == UI_CHILL)      triggerChillPrank((PrankType)rp);
      else if (s_face.screen == UI_HIPSTER)    triggerHipsterPrank((PrankType)rp);
      else if (s_face.screen == UI_GRUMPY)   triggerGrumpyPrank((PrankType)rp);
      else {
        stopFight();
        s_face.screen = UI_FACE;
        triggerPrank((PrankType)rp);
      }
    }
  }
  if (s_face.prank != PRANK_NONE && now >= s_face.prankUntilMs) {
    s_face.prank = PRANK_NONE;
  }


  // 1b-v1.6 Remote actions from web portal + Fight Mode + Real-World Alerts
  if (s_remoteAction.length() > 0) {
    String act = s_remoteAction;
    s_remoteAction = "";
    if (s_alarmRinging) act = "";  // v1.6.4: don't let portal actions interrupt a ringing alarm
    if (!s_holdingTalk && !s_face.recording && s_face.screen != UI_CALIBRATE) {
      if (act == "swap_hothead")       enterSoloChar(CHAR_HOTHEAD, true);
      else if (act == "swap_chill")   enterSoloChar(CHAR_CHILL, true);
      else if (act == "swap_hipster")      enterSoloChar(CHAR_HIPSTER, true);
      else if (act == "swap_grumpy")     enterSoloChar(CHAR_GRUMPY, true);
      else if (act == "open_roster") { stopFight(); s_face.rosterPickMode = 0; s_face.screen = UI_ROSTER; }
      else if (act == "fight" || act == "fight_hs") startFightMatchup(CHAR_HOTHEAD, CHAR_CHILL);
      else if (act == "fight_dm")      startFightMatchup(CHAR_HIPSTER, CHAR_GRUMPY);
      else if (act == "fight_hd")      startFightMatchup(CHAR_HOTHEAD, CHAR_HIPSTER);
      else if (act == "fight_hm")      startFightMatchup(CHAR_HOTHEAD, CHAR_GRUMPY);
      else if (act == "fight_sd")      startFightMatchup(CHAR_CHILL, CHAR_HIPSTER);
      else if (act == "fight_sm")      startFightMatchup(CHAR_CHILL, CHAR_GRUMPY);
      else if (act == "chill_chill")  { enterSoloChar(CHAR_CHILL, false); playChillCat(SH_CHILL); }
      else if (act == "chill_munchies"){ enterSoloChar(CHAR_CHILL, false); playChillCat(SH_MUNCHIES); }
      else if (act == "hipster_hottake")   { enterSoloChar(CHAR_HIPSTER, false); playHipsterCat(DM_HOTTAKE); }
      else if (act == "hipster_factcheck") { enterSoloChar(CHAR_HIPSTER, false); playHipsterCat(DM_FACTCHECK); }
      else if (act == "grumpy_rant")     { enterSoloChar(CHAR_GRUMPY, false); playGrumpyCat(MG_RANT); }
      else if (act == "grumpy_grouch")  { enterSoloChar(CHAR_GRUMPY, false); playGrumpyCat(MG_GROUCH); }
      else if (act.startsWith("chill_prank_")) {
        enterSoloChar(CHAR_CHILL, false);
        String pt = act.substring(13);
        if (pt == "water")       triggerChillPrank(PRANK_WATER);
        else if (pt == "horn")   triggerChillPrank(PRANK_HORN);
        else if (pt == "wrench") triggerChillPrank(PRANK_WRENCH);
        else if (pt == "splat")  triggerChillPrank(PRANK_SPLAT);
        else if (pt == "cap")    triggerChillPrank(PRANK_CAP);
      } else if (act.startsWith("hipster_prank_")) {
        enterSoloChar(CHAR_HIPSTER, false);
        String pt = act.substring(10);
        if (pt == "water")       triggerHipsterPrank(PRANK_WATER);
        else if (pt == "horn")   triggerHipsterPrank(PRANK_HORN);
        else if (pt == "wrench") triggerHipsterPrank(PRANK_WRENCH);
        else if (pt == "splat")  triggerHipsterPrank(PRANK_SPLAT);
        else if (pt == "cap")    triggerHipsterPrank(PRANK_CAP);
      } else if (act.startsWith("grumpy_prank_")) {
        enterSoloChar(CHAR_GRUMPY, false);
        String pt = act.substring(11);
        if (pt == "water")       triggerGrumpyPrank(PRANK_WATER);
        else if (pt == "horn")   triggerGrumpyPrank(PRANK_HORN);
        else if (pt == "wrench") triggerGrumpyPrank(PRANK_WRENCH);
        else if (pt == "splat")  triggerGrumpyPrank(PRANK_SPLAT);
        else if (pt == "cap")    triggerGrumpyPrank(PRANK_CAP);
      }
    }
  }

  updateFight(now);
  if (s_face.chill < 84.0f)   s_face.chill   = min(84.0f, s_face.chill + 0.02f);
  if (s_face.snark > 65.0f)    s_face.snark    = max(65.0f, s_face.snark - 0.01f);
  if (s_face.grumpMeter > 75.0f) s_face.grumpMeter = max(75.0f, s_face.grumpMeter - 0.01f);

  // 1c. Whack-a-Spark game loop update
  if (s_face.screen == UI_GAME_SPARK) {
    sparkGameUpdate(now);
  }

  // 2. Ambient Mic Noise Trigger
  if (s_face.screen == UI_FACE && !s_holdingTalk && !s_alarmRinging &&       !audioIsPlaying() && audioConsumeNoiseTrigger()) {
    addRage(10.0f);
    if (s_face.rage < 99.5f) {
      s_face.bannerText = "QUIET DOWN OVER THERE!";
      s_face.bannerUntilMs = now + 2200;
      audioPlayCategory(CAT_NOISE);
    }
  }

  // 3. Idle eye darting
  if (now - s_lastLookMs > 2800) {
    s_lastLookMs = now;
    s_face.lookTargetX = (random(-10, 11)) * 0.08f;
    s_face.lookTargetY = (random(-6, 7)) * 0.08f;
  }

  // 4. AXP2101 VBUS / Charger / Unplug & Low-Battery reactions
  if (s_pmuReady && now - s_lastVbusMs >= 250) {
    s_lastVbusMs = now;
    bool vbusNow = s_pmu.isVbusIn();
    s_face.charging = s_pmu.isCharging();
    if (!s_vbusInit) {
      s_vbusStable = vbusNow;
      s_vbusPending = vbusNow;
      s_vbusInit = true;
      s_face.usbPlugged = vbusNow;
    } else if (vbusNow != s_vbusPending) {
      s_vbusPending = vbusNow;
      s_vbusPendingSinceMs = now;
    } else if (s_vbusPending != s_vbusStable && (now - s_vbusPendingSinceMs >= 800)) {
      s_vbusStable = s_vbusPending;
      s_face.usbPlugged = s_vbusStable;
      if (now >= 4000 && !s_holdingTalk && !s_face.recording && !webPortalIsOtaActive() && !s_alarmRinging) {
        if (!s_vbusStable) {
          // USB Unplugged!
          Serial.println("[PMU] USB Unplugged!");
          s_face.powerEvent = PWR_EVT_UNPLUGGED;
          s_face.powerEventUntilMs = now + 2800;
          if (s_face.screen == UI_CHILL && chillPackReady()) {
            String p, c; if (chillPickClip(SH_UNPLUG, p, c)) { s_face.bannerText = c; s_face.bannerUntilMs = now + 4000; audioPlaySfxThenFile(SFX_UNPLUG, p, true); }
          } else if (s_face.screen == UI_HIPSTER && hipsterPackReady()) {
            String p, c; if (hipsterPickClip(DM_UNPLUG, p, c)) { s_face.bannerText = c; s_face.bannerUntilMs = now + 4000; audioPlaySfxThenFile(SFX_UNPLUG, p, true); }
          } else if (s_face.screen == UI_GRUMPY && grumpyPackReady()) {
            String p, c; if (grumpyPickClip(MG_UNPLUG, p, c)) { s_face.bannerText = c; s_face.bannerUntilMs = now + 4000; audioPlaySfxThenFile(SFX_UNPLUG, p, true); }
          } else {
          addRage(12.0f);
          if (s_face.rage < 99.5f) {
            s_face.bannerText = "HEY! PLUG ME BACK IN!";
            s_face.bannerUntilMs = now + 3000;
            audioPlaySfxAndCategory(SFX_UNPLUG, CAT_TELL_OFF);
          }
          }
        } else {
          // USB Plugged In!
          Serial.println("[PMU] USB Plugged In!");
          s_face.powerEvent = PWR_EVT_PLUGGED;
          s_face.powerEventUntilMs = now + 2400;
          s_face.lowBattWarn = false;
          s_lowBattAlerted = false;
          s_face.rage = max(12.0f, s_face.rage - 10.0f);
          s_face.bannerText = "ABOUT TIME, CHEAPSKATE!";
          s_face.bannerUntilMs = now + 3000;
          audioPlaySfxAndCategory(SFX_PLUG_IN, CAT_BOOT);
        }
      }
    }
  }

  if (s_pmuReady && now - s_lastBatMs >= 5000) {
    s_lastBatMs = now;
    s_face.batteryPct = s_pmu.isBatteryConnect() ? s_pmu.getBatteryPercent() : -1;
    if (s_face.batteryPct >= 0) {
      if (s_face.batteryPct > 25 || s_face.usbPlugged) {
        s_lowBattAlerted = false;
        s_face.lowBattWarn = false;
      } else if (s_face.batteryPct < 20 && !s_face.usbPlugged) {
        s_face.lowBattWarn = true;
        if (!s_lowBattAlerted && now >= 4000 && !s_holdingTalk && !s_face.recording && !webPortalIsOtaActive() && !s_alarmRinging) {
          s_lowBattAlerted = true;
          s_face.powerEvent = PWR_EVT_LOW_BATT;
          s_face.powerEventUntilMs = now + 3200;
          s_face.bannerText = "I'M DYING HERE! FEED ME!";
          s_face.bannerUntilMs = now + 3500;
          audioPlaySfxAndCategory(SFX_LOW_BATT, CAT_TELL_OFF);
        }
      }
    }
  }

  // v1.6.3 Screensaver manager
  {
    uint32_t ssNow = millis();
    bool busy = audioIsPlaying() || s_fightActive || s_holdingTalk || s_face.recording ||
                webPortalIsOtaActive() || touching || s_ssAbsorbTouch || s_face.prank != PRANK_NONE ||
                s_alarmRinging;  // v1.6.4: never start the screensaver during an alarm
    if (busy) s_lastActivityMs = ssNow;
    int testMode;
    if (screensaverConsumeTest(testMode)) {
      if (!webPortalIsOtaActive() && s_face.screen != UI_CALIBRATE && !s_alarmRinging) ssEnter(testMode);
    }
    // any remote prank/action wakes the screensaver
    if (s_ssRemoteWake) { s_ssRemoteWake = false; s_lastActivityMs = ssNow; if (screensaverIsActive() && !s_alarmRinging) ssWake(); }
    if (screensaverIsActive() && busy && !touching && !s_ssAbsorbTouch) ssWake();
    if (!screensaverIsActive() && g_cfg.ssTimeoutMin > 0 && !busy && s_face.screen != UI_CALIBRATE &&
        ssNow >= s_lastActivityMs && (ssNow - s_lastActivityMs) >= (uint32_t)g_cfg.ssTimeoutMin * 60000UL) {
      ssEnter(-1);
    }
    // smooth backlight fade toward target
    uint8_t want = s_alarmRinging ? 100 : (screensaverIsActive() ? g_cfg.ssBright : g_cfg.brightness);
    s_blTarget = want;
    if (s_blCurrent != s_blTarget && now - s_blFadeMs >= 20) {
      s_blFadeMs = now;
      int diff = (int)s_blTarget - (int)s_blCurrent;
      int step = diff > 0 ? min(diff, 3) : max(diff, -4);
      setBacklightPct((uint8_t)((int)s_blCurrent + step));
    }
  }

  // 4b. NTP / RTC / Open-Meteo local weather background loop
  clockWeatherLoop(webPortalIsWifiConnected(), webPortalIsOtaActive());

  // 5. Render at ~30 FPS
  if (now - s_lastFrameMs >= 33) {
    float dt = (now - s_lastFrameMs) * 0.001f;
    s_lastFrameMs = now;

    if (!audioIsPlaying() && !s_holdingTalk && s_face.rage > 12.0f) {
      s_face.rage = max(12.0f, s_face.rage - dt * 1.4f);
    }

    s_face.mouthLevel    = audioGetMouthLevel();
    s_face.wifiConnected = webPortalIsWifiConnected();
    s_face.apActive      = webPortalIsApActive();
    if (s_face.screen == UI_WEATHER) {
      clockWeatherGetClock(s_face.clock);
      clockWeatherGetWeather(s_face.weather);
    }

    if (screensaverIsActive()) {
      screensaverTick(now, ssStatus());
    } else {
      faceRender(s_face);
    }
  }
}
