#pragma once
#include <Arduino.h>

struct HotheadConfig {
  String wifiSsid;
  String wifiPass;
  String apiBase;      // e.g. https://api.openai.com/v1 or https://api.x.ai/v1
  String apiKey;
  String chatModel;    // e.g. gpt-4o-mini or grok-3-mini
  String sttModel;     // e.g. whisper-1
  String ttsBase;      // optional separate TTS base (defaults to apiBase)
  String ttsKey;       // optional separate TTS key (defaults to apiKey)
  String ttsModel;     // e.g. tts-1
  String ttsVoice;     // e.g. onyx or ash
  uint8_t aiPersona;   // 0=Grumpy Mechanic, 1=Shop Hustler, 2=Roast Battle, 3=PG-13 Grump
  String customPrompt; // optional custom system prompt (overrides aiPersona when non-empty)
  uint8_t volume;      // 10..100
  uint8_t brightness;  // 15..100
  bool micTrigger;     // ambient noise interrupt ON/OFF
  uint8_t micSens;     // 1..10 (10 = most sensitive)
  bool flipScreen;     // false = rotation 1, true = rotation 3
  bool touchCalValid;
  bool tcSwapXY;
  int16_t tcX0;        // raw coord at screen X=36
  int16_t tcX1;        // raw coord at screen X=444
  int16_t tcY0;        // raw coord at screen Y=36
  int16_t tcY1;        // raw coord at screen Y=284
  // v1.4 Mini-Games persistence
  uint16_t hsSpark;    // Whack-a-Spark high score
  int32_t  bjChips;    // Hothead Blackjack bankroll
  // v1.6 Real-World Event Alerts (Bambu A2L LAN, NWS, Market/Crypto, Major News)
  bool   bambuEnabled;
  String bambuIp;
  String bambuCode;
  String bambuSerial;
  bool   alertsWeather;
  bool   alertsMarket;
  bool   alertsNews;
  String newsFeedUrl;
  // v1.6.3 Screensaver
  uint8_t ssMode;       // 0=Neon Sign, 1=Stealth Clock, 2=Bouncing Roster, 3=Shop Sparks, 4=SD Slideshow
  uint8_t ssTimeoutMin; // idle minutes before screensaver, 0 = OFF
  uint8_t ssBright;     // 5..100 backlight % while screensaver is on
  // v1.6.4 Screaming Insult Alarm
  bool    alarmEnabled; // NVS alm_en, default false
  uint8_t alarmHour;    // 0..23, default 7
  uint8_t alarmMin;     // 0..59, default 0
  // Public build: weather location is user-configurable (no hardcoded place)
  String  wxLat;        // decimal latitude,  "" = not set
  String  wxLon;        // decimal longitude, "" = not set
  String  wxPlace;      // optional short label shown on the weather screen
  uint8_t alarmChar;    // 0=Hothead, 1=Chill, 2=Hipster, 3=GRUMPY, 4=Random, default 0
};

extern HotheadConfig g_cfg;

void configLoad();
void configSave();
void configSaveGames();
bool configLoadFromSD();
bool configHasWifi();
bool configHasAI();
