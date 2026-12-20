#pragma once
#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include "clock_weather.h"
#include "mini_games.h"

enum UiScreen : uint8_t {
  UI_FACE = 0,
  UI_SETTINGS,
  UI_CALIBRATE,
  UI_WEATHER,
  UI_GAMES,
  UI_GAME_SPARK,
  UI_GAME_BLACKJACK,
  UI_CHILL,
  UI_FIGHT,
  UI_HIPSTER,
  UI_GRUMPY,
  UI_ROSTER
};

enum FaceHitZone : uint8_t {
  HIT_NONE = 0,
  HIT_EYE_LEFT,
  HIT_EYE_RIGHT,
  HIT_FACE,
  HIT_BTN_ROAST,
  HIT_BTN_TELL_OFF,
  HIT_BTN_HOLD_TALK,
  HIT_BTN_SETTINGS,
  HIT_BTN_PRANKS,
  HIT_PRANK_WATER,
  HIT_PRANK_HORN,
  HIT_PRANK_WRENCH,
  HIT_PRANK_SPLAT,
  HIT_PRANK_CAP,
  HIT_PRANK_BACK,
  HIT_CAP,
  HIT_TOP_WEATHER,
  HIT_TOP_GAMES,
  HIT_TOP_SWAP,
  HIT_TOP_FIGHT
};

enum PrankType : uint8_t {
  PRANK_NONE = 0,
  PRANK_WATER,
  PRANK_HORN,
  PRANK_WRENCH,
  PRANK_SPLAT,
  PRANK_CAP
};

enum PowerEvent : uint8_t {
  PWR_EVT_NONE = 0,
  PWR_EVT_UNPLUGGED,
  PWR_EVT_PLUGGED,
  PWR_EVT_LOW_BATT
};

struct FaceState {
  float rage;              // 0.0 .. 100.0
  float chill;             // 0.0 .. 100.0 (v1.5 Chill chill meter)
  float mouthLevel;        // 0.0 .. 1.0 real-time RMS
  float lookTargetX;       // -1.0 .. +1.0
  float lookTargetY;       // -1.0 .. +1.0
  uint32_t eyePokeUntilMs; // > millis() -> squint "> <"
  uint32_t flashUntilMs;   // > millis() -> meltdown flash
  bool recording;
  uint32_t recordStartMs;
  bool aiThinking;
  String bannerText;
  uint32_t bannerUntilMs;
  int batteryPct;          // -1 if unknown
  bool wifiConnected;
  bool apActive;
  bool sdReady;
  UiScreen screen;
  uint8_t calStep;
  // v1.3 Prank / Torment Mode
  bool prankBarOpen;
  PrankType prank;
  uint32_t prankStartMs;
  uint32_t prankUntilMs;
  uint8_t prankVariant;    // splat: 0 = tomato, 1 = shop grease
  // v1.4 Charger / Unplug / Low-Battery
  bool usbPlugged;
  bool charging;
  bool lowBattWarn;
  PowerEvent powerEvent;
  uint32_t powerEventUntilMs;
  // v1.4 Web OTA overlay
  bool otaActive;
  int  otaPercent;
  String otaStatus;
  // v1.4 Clock & Weather snapshot
  ClockData clock;
  WeatherData weather;
  // v1.4 Visual touch feedback ripple
  int16_t tapX;
  int16_t tapY;
  uint32_t tapUntilMs;
  // v1.5 Chill & Fight Mode state
  bool chillReady;
  uint8_t fightSpeaker;    // 0 = idle, 1 = left fighter speaking, 2 = right fighter speaking
  uint8_t fightTurnIdx;
  uint8_t fightTurnTotal;
  uint8_t fightPrankTarget;// 0 = none, 1 = left fighter, 2 = right fighter
  // v1.6 4-Character Fight Roster
  bool hipsterReady;
  bool grumpyReady;
  float snark;              // 0.0 .. 100.0 (Hipster snark meter)
  float grumpMeter;           // 0.0 .. 100.0 (Grumpy meter)
  uint8_t fightLeft;       // RosterChar 0..3
  uint8_t fightRight;      // RosterChar 0..3
  uint8_t rosterPickMode;  // 0 = pick Solo, 1 = pick Fighter 1, 2 = pick Fighter 2
  uint8_t rosterFirstFighter;
  // v1.6.5 3-Round Fight Mode (HP bars, round splash, hit shake, K.O.)
  uint8_t fightRound;        // 1..3
  uint8_t fightRoundTotal;   // 3
  uint8_t fightHpLeft;       // 0..100
  uint8_t fightHpRight;      // 0..100
  uint8_t fightHitSlot;      // 0 = none, 1 = left took a hit, 2 = right took a hit
  uint32_t fightHitUntilMs;
  uint8_t fightWinner;       // 0 = none, 1 = left wins, 2 = right wins
  String fightSplashText;
  uint32_t fightSplashUntilMs;
  // v1.6.6 SMACK buttons: hit burst + floating damage callout
  uint8_t fightSmackSlot;      // 0 = none, 1 = left smacked, 2 = right smacked
  uint8_t fightSmackDmg;       // HP actually removed (0 = blocked by Hothead floor)
  uint32_t fightSmackStartMs;
  uint32_t fightSmackUntilMs;
};

// v1.6.4 Screaming Insult Alarm overlay (drawn on top of whatever screen is shown)
void faceSetAlarmOverlay(bool ringing, const char* timeStr, bool snoozedMsg);

bool faceInit(Arduino_GFX* display);
void faceRender(const FaceState& st);
Arduino_Canvas* faceGetCanvas(); // v1.6.3: existing 480x320 canvas, reused as screensaver scratch
FaceHitZone faceHitTest(int16_t x, int16_t y, bool prankBarOpen = false);
uint32_t facePrankDurationMs(PrankType p);
// Returns true if a settings button was tapped and handled
bool settingsHandleTap(int16_t x, int16_t y, bool& outFlipChanged, bool& outResetRage, bool& outStartCal);
