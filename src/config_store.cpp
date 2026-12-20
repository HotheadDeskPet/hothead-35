#include "config_store.h"
#include "board_pins.h"
#include <Preferences.h>
#include <SD.h>
#include <ArduinoJson.h>

HotheadConfig g_cfg;
static Preferences s_prefs;

void configLoad() {
  s_prefs.begin("hothead", true);
  g_cfg.wifiSsid     = s_prefs.getString("ssid", "");
  g_cfg.wifiPass     = s_prefs.getString("pass", "");
  g_cfg.wxLat        = s_prefs.getString("wx_lat", "");
  g_cfg.wxLon        = s_prefs.getString("wx_lon", "");
  g_cfg.wxPlace      = s_prefs.getString("wx_place", "");
  g_cfg.apiBase      = s_prefs.getString("api_base", "https://api.openai.com/v1");
  g_cfg.apiKey       = s_prefs.getString("api_key", "");
  g_cfg.chatModel    = s_prefs.getString("chat_mod", "gpt-4o-mini");
  g_cfg.sttModel     = s_prefs.getString("stt_mod", "whisper-1");
  g_cfg.ttsBase      = s_prefs.getString("tts_base", "");
  g_cfg.ttsKey       = s_prefs.getString("tts_key", "");
  g_cfg.ttsModel     = s_prefs.getString("tts_mod", "tts-1");
  g_cfg.ttsVoice     = s_prefs.getString("tts_vox", "onyx");
  g_cfg.aiPersona    = s_prefs.getUChar("ai_pers", 0);
  g_cfg.customPrompt = s_prefs.getString("ai_pmpt", "");
  g_cfg.volume       = s_prefs.getUChar("vol", 82);
  g_cfg.brightness   = s_prefs.getUChar("bright", 90);
  g_cfg.micTrigger   = s_prefs.getBool("mic_en", true);
  g_cfg.micSens      = s_prefs.getUChar("mic_sens", 5);
  g_cfg.flipScreen    = s_prefs.getBool("flip", false);
  g_cfg.touchCalValid = s_prefs.getBool("tcal", false);
  g_cfg.tcSwapXY      = s_prefs.getBool("tcsw", true);
  g_cfg.tcX0          = s_prefs.getShort("tcx0", 444);
  g_cfg.tcX1          = s_prefs.getShort("tcx1", 36);
  g_cfg.tcY0          = s_prefs.getShort("tcy0", 36);
  g_cfg.tcY1          = s_prefs.getShort("tcy1", 284);
  g_cfg.hsSpark       = s_prefs.getUShort("hs_spark", 0);
  g_cfg.bjChips       = s_prefs.getInt("bj_chips", 500);
  // v1.6 Real-World Event Alerts
  g_cfg.bambuEnabled  = s_prefs.getBool("bm_en", false);
  g_cfg.bambuIp       = s_prefs.getString("bm_ip", "");
  g_cfg.bambuCode     = s_prefs.getString("bm_code", "");
  g_cfg.bambuSerial   = s_prefs.getString("bm_ser", "");
  g_cfg.alertsWeather = s_prefs.getBool("al_wx", true);
  g_cfg.alertsMarket  = s_prefs.getBool("al_mkt", true);
  g_cfg.alertsNews    = s_prefs.getBool("al_nws", true);
  g_cfg.newsFeedUrl   = s_prefs.getString("nws_url", "");
  // v1.6.3 Screensaver
  g_cfg.ssMode        = s_prefs.getUChar("ss_mode", 0);
  g_cfg.ssTimeoutMin  = s_prefs.getUChar("ss_min", 3);
  g_cfg.ssBright      = s_prefs.getUChar("ss_bright", 35);
  // v1.6.4 Screaming Insult Alarm
  g_cfg.alarmEnabled  = s_prefs.getBool("alm_en", false);
  g_cfg.alarmHour     = s_prefs.getUChar("alm_hr", 7);
  g_cfg.alarmMin      = s_prefs.getUChar("alm_mn", 0);
  g_cfg.alarmChar     = s_prefs.getUChar("alm_ch", 0);
  s_prefs.end();

  if (g_cfg.aiPersona > 3) g_cfg.aiPersona = 0;
  if (g_cfg.volume < 10) g_cfg.volume = 10;
  if (g_cfg.volume > 100) g_cfg.volume = 100;
  if (g_cfg.brightness < 15) g_cfg.brightness = 15;
  if (g_cfg.brightness > 100) g_cfg.brightness = 100;
  if (g_cfg.micSens < 1) g_cfg.micSens = 1;
  if (g_cfg.micSens > 10) g_cfg.micSens = 10;
  if (g_cfg.bjChips < 0) g_cfg.bjChips = 500;
  if (g_cfg.ssMode > 4) g_cfg.ssMode = 0;
  if (g_cfg.ssTimeoutMin > 120) g_cfg.ssTimeoutMin = 3;
  if (g_cfg.ssBright < 5) g_cfg.ssBright = 5;
  if (g_cfg.ssBright > 100) g_cfg.ssBright = 100;
  if (g_cfg.alarmHour > 23) g_cfg.alarmHour = 7;
  if (g_cfg.alarmMin > 59) g_cfg.alarmMin = 0;
  if (g_cfg.alarmChar > 4) g_cfg.alarmChar = 0;
}

void configSave() {
  s_prefs.begin("hothead", false);
  s_prefs.putString("ssid", g_cfg.wifiSsid);
  s_prefs.putString("pass", g_cfg.wifiPass);
  s_prefs.putString("wx_lat", g_cfg.wxLat);
  s_prefs.putString("wx_lon", g_cfg.wxLon);
  s_prefs.putString("wx_place", g_cfg.wxPlace);
  s_prefs.putString("api_base", g_cfg.apiBase);
  s_prefs.putString("api_key", g_cfg.apiKey);
  s_prefs.putString("chat_mod", g_cfg.chatModel);
  s_prefs.putString("stt_mod", g_cfg.sttModel);
  s_prefs.putString("tts_base", g_cfg.ttsBase);
  s_prefs.putString("tts_key", g_cfg.ttsKey);
  s_prefs.putString("tts_mod", g_cfg.ttsModel);
  s_prefs.putString("tts_vox", g_cfg.ttsVoice);
  s_prefs.putUChar("ai_pers", g_cfg.aiPersona);
  s_prefs.putString("ai_pmpt", g_cfg.customPrompt);
  s_prefs.putUChar("vol", g_cfg.volume);
  s_prefs.putUChar("bright", g_cfg.brightness);
  s_prefs.putBool("mic_en", g_cfg.micTrigger);
  s_prefs.putUChar("mic_sens", g_cfg.micSens);
  s_prefs.putBool("flip", g_cfg.flipScreen);
  s_prefs.putBool("tcal", g_cfg.touchCalValid);
  s_prefs.putBool("tcsw", g_cfg.tcSwapXY);
  s_prefs.putShort("tcx0", g_cfg.tcX0);
  s_prefs.putShort("tcx1", g_cfg.tcX1);
  s_prefs.putShort("tcy0", g_cfg.tcY0);
  s_prefs.putShort("tcy1", g_cfg.tcY1);
  s_prefs.putUShort("hs_spark", g_cfg.hsSpark);
  s_prefs.putInt("bj_chips", g_cfg.bjChips);
  // v1.6 Real-World Event Alerts
  s_prefs.putBool("bm_en", g_cfg.bambuEnabled);
  s_prefs.putString("bm_ip", g_cfg.bambuIp);
  s_prefs.putString("bm_code", g_cfg.bambuCode);
  s_prefs.putString("bm_ser", g_cfg.bambuSerial);
  s_prefs.putBool("al_wx", g_cfg.alertsWeather);
  s_prefs.putBool("al_mkt", g_cfg.alertsMarket);
  s_prefs.putBool("al_nws", g_cfg.alertsNews);
  s_prefs.putString("nws_url", g_cfg.newsFeedUrl);
  // v1.6.3 Screensaver
  s_prefs.putUChar("ss_mode", g_cfg.ssMode);
  s_prefs.putUChar("ss_min", g_cfg.ssTimeoutMin);
  s_prefs.putUChar("ss_bright", g_cfg.ssBright);
  // v1.6.4 Screaming Insult Alarm
  s_prefs.putBool("alm_en", g_cfg.alarmEnabled);
  s_prefs.putUChar("alm_hr", g_cfg.alarmHour);
  s_prefs.putUChar("alm_mn", g_cfg.alarmMin);
  s_prefs.putUChar("alm_ch", g_cfg.alarmChar);
  s_prefs.end();
}

void configSaveGames() {
  s_prefs.begin("hothead", false);
  s_prefs.putUShort("hs_spark", g_cfg.hsSpark);
  s_prefs.putInt("bj_chips", g_cfg.bjChips);
  s_prefs.end();
}

bool configLoadFromSD() {
  if (!g_sdMounted) return false;
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  File f = SD.open("/hothead/config.json", FILE_READ);
  if (!f) {
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    return false;
  }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);

  if (err) {
    Serial.printf("[CFG] SD config.json parse error: %s\n", err.c_str());
    return false;
  }

  bool changed = false;
  auto applyStr = [&](const char* key, String& dst) {
    if (doc[key].is<const char*>()) {
      String v = doc[key].as<const char*>();
      if (v.length() > 0 && v != dst) { dst = v; changed = true; }
    }
  };
  applyStr("wifi_ssid",     g_cfg.wifiSsid);
  applyStr("wifi_pass",     g_cfg.wifiPass);
  applyStr("wx_lat",        g_cfg.wxLat);
  applyStr("wx_lon",        g_cfg.wxLon);
  applyStr("wx_place",      g_cfg.wxPlace);
  applyStr("api_base",      g_cfg.apiBase);
  applyStr("api_key",       g_cfg.apiKey);
  applyStr("chat_model",    g_cfg.chatModel);
  applyStr("stt_model",     g_cfg.sttModel);
  applyStr("tts_base",      g_cfg.ttsBase);
  applyStr("tts_key",       g_cfg.ttsKey);
  applyStr("tts_model",     g_cfg.ttsModel);
  applyStr("tts_voice",     g_cfg.ttsVoice);
  applyStr("custom_prompt", g_cfg.customPrompt);
  applyStr("bambu_ip",      g_cfg.bambuIp);
  applyStr("bambu_code",    g_cfg.bambuCode);
  applyStr("bambu_serial",  g_cfg.bambuSerial);
  applyStr("news_feed_url", g_cfg.newsFeedUrl);

  if (doc["ai_persona"].is<int>())     { g_cfg.aiPersona     = constrain(doc["ai_persona"].as<int>(), 0, 3); changed = true; }
  if (doc["volume"].is<int>())         { g_cfg.volume        = constrain(doc["volume"].as<int>(), 10, 100); changed = true; }
  if (doc["brightness"].is<int>())     { g_cfg.brightness    = constrain(doc["brightness"].as<int>(), 15, 100); changed = true; }
  if (doc["mic_trigger"].is<bool>())   { g_cfg.micTrigger    = doc["mic_trigger"].as<bool>(); changed = true; }
  if (doc["mic_sens"].is<int>())       { g_cfg.micSens       = constrain(doc["mic_sens"].as<int>(), 1, 10); changed = true; }
  if (doc["bambu_enabled"].is<bool>()) { g_cfg.bambuEnabled  = doc["bambu_enabled"].as<bool>(); changed = true; }
  if (doc["alerts_weather"].is<bool>()){ g_cfg.alertsWeather = doc["alerts_weather"].as<bool>(); changed = true; }
  if (doc["alerts_market"].is<bool>()) { g_cfg.alertsMarket  = doc["alerts_market"].as<bool>(); changed = true; }
  if (doc["alerts_news"].is<bool>())   { g_cfg.alertsNews    = doc["alerts_news"].as<bool>(); changed = true; }
  if (doc["screensaver_mode"].is<int>())        { g_cfg.ssMode       = constrain(doc["screensaver_mode"].as<int>(), 0, 4); changed = true; }
  if (doc["screensaver_timeout_min"].is<int>()) { g_cfg.ssTimeoutMin = constrain(doc["screensaver_timeout_min"].as<int>(), 0, 120); changed = true; }
  if (doc["screensaver_bright"].is<int>())      { g_cfg.ssBright     = constrain(doc["screensaver_bright"].as<int>(), 5, 100); changed = true; }
  if (doc["alarm_enabled"].is<bool>()) { g_cfg.alarmEnabled = doc["alarm_enabled"].as<bool>(); changed = true; }
  if (doc["alarm_hour"].is<int>())    { g_cfg.alarmHour    = constrain(doc["alarm_hour"].as<int>(), 0, 23); changed = true; }
  if (doc["alarm_min"].is<int>())     { g_cfg.alarmMin     = constrain(doc["alarm_min"].as<int>(), 0, 59); changed = true; }
  if (doc["alarm_char"].is<int>())    { g_cfg.alarmChar    = constrain(doc["alarm_char"].as<int>(), 0, 4); changed = true; }

  if (changed) {
    configSave();
    Serial.println("[CFG] Loaded & saved overrides from SD:/hothead/config.json");
  }
  return true;
}

bool configHasWifi() {
  return g_cfg.wifiSsid.length() > 0;
}

bool configHasAI() {
  return g_cfg.apiKey.length() > 8 && g_cfg.apiBase.length() > 8;
}
