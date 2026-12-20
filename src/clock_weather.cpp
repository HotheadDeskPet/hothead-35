#include "clock_weather.h"
#include "board_pins.h"
#include "config_store.h"
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include <esp_sntp.h>

// Weather location comes from Settings (wx_lat / wx_lon / wx_place); nothing is hardcoded.
// Open-Meteo, free, no API key.
static String weatherUrl() {
  String u = "http://api.open-meteo.com/v1/forecast?";  // plain HTTP: no TLS, tiny DRAM use
  u += "latitude=" + String(g_cfg.wxLat.toFloat(), 4) + "&longitude=" + String(g_cfg.wxLon.toFloat(), 4);
  return u +
  "&current=temperature_2m,apparent_temperature,weather_code,wind_speed_10m"
  "&daily=temperature_2m_max,temperature_2m_min"
  "&temperature_unit=fahrenheit&wind_speed_unit=mph"
  "&timezone=auto";
}

static const char* kTzSpec = "EST5EDT,M3.2.0,M11.1.0";

static WeatherData s_wx = {};
static SemaphoreHandle_t s_wxMutex = nullptr;
static bool s_ntpStarted = false;
static bool s_rtcSyncedFromNtp = false;
static bool s_ntpCompleted = false;
static uint32_t s_lastNtpSyncMs = 0;
static uint32_t s_lastWxAttemptMs = 0;
static volatile bool s_wxTaskRunning = false;
static uint8_t s_heckleIdx = 0;

// ---------------------------------------------------------------------------
// PCF85063 RTC Direct I2C Driver (0x51)
// ---------------------------------------------------------------------------
static inline uint8_t bcd2dec(uint8_t v) { return ((v >> 4) * 10) + (v & 0x0F); }
static inline uint8_t dec2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

static bool pcf85063Read(struct tm& out) {
  Wire.beginTransmission(I2C_ADDR_PCF85063);
  Wire.write(0x04); // Seconds register
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)I2C_ADDR_PCF85063, (uint8_t)7) != 7) return false;

  uint8_t sec  = Wire.read();
  uint8_t min  = Wire.read() & 0x7F;
  uint8_t hour = Wire.read() & 0x3F;
  uint8_t day  = Wire.read() & 0x3F;
  uint8_t wday = Wire.read() & 0x07;
  uint8_t mon  = Wire.read() & 0x1F;
  uint8_t year = Wire.read();

  if (sec & 0x80) return false; // OS (oscillator stop) bit set -> invalid time
  int yr = 2000 + bcd2dec(year);
  int mo = bcd2dec(mon);
  int dy = bcd2dec(day);
  if (yr < 2024 || yr > 2099 || mo < 1 || mo > 12 || dy < 1 || dy > 31) return false;

  memset(&out, 0, sizeof(out));
  out.tm_sec  = bcd2dec(sec & 0x7F);
  out.tm_min  = bcd2dec(min);
  out.tm_hour = bcd2dec(hour);
  out.tm_mday = dy;
  out.tm_wday = wday;
  out.tm_mon  = mo - 1;
  out.tm_year = yr - 1900;
  out.tm_isdst = -1;
  return true;
}

static bool pcf85063Write(const struct tm& t) {
  if (t.tm_year + 1900 < 2024 || t.tm_year + 1900 > 2099) return false;
  Wire.beginTransmission(I2C_ADDR_PCF85063);
  Wire.write(0x04);
  Wire.write(dec2bcd((uint8_t)t.tm_sec) & 0x7F); // clears OS bit
  Wire.write(dec2bcd((uint8_t)t.tm_min));
  Wire.write(dec2bcd((uint8_t)t.tm_hour));
  Wire.write(dec2bcd((uint8_t)t.tm_mday));
  Wire.write((uint8_t)(t.tm_wday & 0x07));
  Wire.write(dec2bcd((uint8_t)(t.tm_mon + 1)));
  Wire.write(dec2bcd((uint8_t)((t.tm_year + 1900) - 2000)));
  return Wire.endTransmission() == 0;
}

static const char* wmoConditionText(int code) {
  if (code == 0) return "CLEAR SKIES";
  if (code == 1) return "MOSTLY CLEAR";
  if (code == 2) return "PARTLY CLOUDY";
  if (code == 3) return "OVERCAST";
  if (code == 45 || code == 48) return "FOGGY";
  if (code >= 51 && code <= 57) return "DRIZZLE";
  if (code >= 61 && code <= 67) return "RAIN";
  if (code >= 71 && code <= 77) return "SNOW";
  if (code >= 80 && code <= 82) return "RAIN SHOWERS";
  if (code == 85 || code == 86) return "SNOW SHOWERS";
  if (code >= 95) return "THUNDERSTORM";
  return "LOCAL WEATHER";
}

static void pickWeatherHeckle(WeatherData& wx, uint8_t idx) {
  static const char* kCold[] = {
    "FREEZIN' MY PLUGS OFF! STAY INSIDE!",
    "TOO DAMN COLD TO TURN A WRENCH!",
    "ICE IN THE LINES! CRANK THE HEATER!"
  };
  static const char* kSnow[] = {
    "SNOW?! BREAK OUT THE SHOVEL, SUCKER!",
    "WHITE CRAP EVERYWHERE. MOVE TO FLORIDA!"
  };
  static const char* kRain[] = {
    "POURIN' OUT! RUST WEATHER, GREAT!",
    "WET OUT THERE — KEEP MY CAP DRY!",
    "RAIN AGAIN?! MY JOINTS ARE ACHIN'!"
  };
  static const char* kHot[] = {
    "MELTIN' LIKE CHEAP SOLDER OUT THERE!",
    "TOO HOT TO THINK! CRANK THE A/C!"
  };
  static const char* kWind[] = {
    "WIND'S GONNA BLOW MY CAP OFF!",
    "GUSTY OUT THERE — HANG ONTO YOUR HAT!"
  };
  static const char* kNice[] = {
    "ACTUALLY NICE OUT. STILL HATE IT.",
    "CLEAR SKIES. GO ENJOY IT!",
    "DECENT OUT THERE. DON'T GET USED TO IT."
  };

  const char* chosen = kNice[idx % 3];
  int c = wx.weatherCode;
  if ((c >= 71 && c <= 77) || c == 85 || c == 86) {
    chosen = kSnow[idx % 2];
  } else if ((c >= 51 && c <= 67) || (c >= 80 && c <= 82) || c >= 95) {
    chosen = kRain[idx % 3];
  } else if (wx.tempF < 35.0f) {
    chosen = kCold[idx % 3];
  } else if (wx.tempF > 85.0f) {
    chosen = kHot[idx % 2];
  } else if (wx.windMph >= 18.0f) {
    chosen = kWind[idx % 2];
  }
  strncpy(wx.heckle, chosen, sizeof(wx.heckle) - 1);
  wx.heckle[sizeof(wx.heckle) - 1] = '\0';
}

static bool weatherLocationSet() {
  return g_cfg.wxLat.length() > 0 && g_cfg.wxLon.length() > 0;
}

static void weatherFetchTask(void* arg) {
  (void)arg;
  if (s_wxMutex) xSemaphoreTake(s_wxMutex, portMAX_DELAY);
  s_wx.fetching = true;
  if (s_wxMutex) xSemaphoreGive(s_wxMutex);

  WiFiClient client;  // plain HTTP (Open-Meteo serves HTTP 200 without redirect)
  HTTPClient http;
  http.setTimeout(5000);
  bool ok = false;

  String url = weatherUrl();
  if (http.begin(client, url)) {
    int code = http.GET();
    if (code == 200) {
      String payload = http.getString();
      JsonDocument doc;
      if (!deserializeJson(doc, payload)) {
        WeatherData nw = {};
        nw.valid       = true;
        nw.fetching    = false;
        nw.tempF       = doc["current"]["temperature_2m"] | 0.0f;
        nw.feelsLikeF  = doc["current"]["apparent_temperature"] | nw.tempF;
        nw.windMph     = doc["current"]["wind_speed_10m"] | 0.0f;
        nw.weatherCode = doc["current"]["weather_code"] | 0;
        nw.highF       = doc["daily"]["temperature_2m_max"][0] | nw.tempF;
        nw.lowF        = doc["daily"]["temperature_2m_min"][0] | nw.tempF;
        strncpy(nw.condition, wmoConditionText(nw.weatherCode), sizeof(nw.condition) - 1);
        pickWeatherHeckle(nw, s_heckleIdx);
        nw.lastUpdateMs = millis();

        if (s_wxMutex) xSemaphoreTake(s_wxMutex, portMAX_DELAY);
        s_wx = nw;
        if (s_wxMutex) xSemaphoreGive(s_wxMutex);
        ok = true;
        Serial.printf("[WX] Local: %.0fF (feels %.0fF), %s, wind %.0f mph\n",
                      nw.tempF, nw.feelsLikeF, nw.condition, nw.windMph);
      }
    } else {
      Serial.printf("[WX] HTTP error %d\n", code);
    }
    http.end();
  }

  if (!ok) {
    if (s_wxMutex) xSemaphoreTake(s_wxMutex, portMAX_DELAY);
    s_wx.fetching = false;
    if (!s_wx.valid) {
      if (WiFi.status() != WL_CONNECTED) {
        strncpy(s_wx.condition, "OFFLINE", sizeof(s_wx.condition) - 1);
        strncpy(s_wx.heckle, "NO WI-FI! LOOK OUT A WINDOW YOURSELF!", sizeof(s_wx.heckle) - 1);
      } else {
        strncpy(s_wx.condition, "RETRYING...", sizeof(s_wx.condition) - 1);
        strncpy(s_wx.heckle, "WEATHER FETCH FAILED - TAP TO RETRY", sizeof(s_wx.heckle) - 1);
      }
    }
    if (s_wxMutex) xSemaphoreGive(s_wxMutex);
  }

  s_wxTaskRunning = false;
  vTaskDelete(nullptr);
}

void clockWeatherInit() {
  s_wxMutex = xSemaphoreCreateMutex();
  setenv("TZ", kTzSpec, 1);
  tzset();

  memset(&s_wx, 0, sizeof(s_wx));
  strncpy(s_wx.condition, "WAITING FOR WI-FI", sizeof(s_wx.condition) - 1);
  strncpy(s_wx.heckle, "CONNECT WI-FI FOR LOCAL WEATHER!", sizeof(s_wx.heckle) - 1);

  // Restore time from PCF85063 RTC on boot so clock works even offline
  struct tm rtcTm = {};
  if (pcf85063Read(rtcTm)) {
    time_t epoch = mktime(&rtcTm);
    if (epoch > 1700000000) {
      struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
      settimeofday(&tv, nullptr);
      Serial.printf("[RTC] PCF85063 restored %04d-%02d-%02d %02d:%02d:%02d\n",
                    rtcTm.tm_year + 1900, rtcTm.tm_mon + 1, rtcTm.tm_mday,
                    rtcTm.tm_hour, rtcTm.tm_min, rtcTm.tm_sec);
    }
  } else {
    Serial.println("[RTC] PCF85063 not set yet (waiting for NTP)");
  }
}

void clockWeatherRequestRefresh() {
  if (!weatherLocationSet()) {
    if (s_wxMutex) xSemaphoreTake(s_wxMutex, portMAX_DELAY);
    strncpy(s_wx.condition, "NO LOCATION SET", sizeof(s_wx.condition) - 1);
    strncpy(s_wx.heckle, "SET LAT/LON IN WEB REMOTE SETTINGS!", sizeof(s_wx.heckle) - 1);
    if (s_wxMutex) xSemaphoreGive(s_wxMutex);
    return;
  }
  if (s_wxTaskRunning || WiFi.status() != WL_CONNECTED) return;
  s_wxTaskRunning = true;
  s_lastWxAttemptMs = millis();
  xTaskCreatePinnedToCore(weatherFetchTask, "wx_fetch", 6144, nullptr, 1, nullptr, 0);
}

void clockWeatherNextHeckle() {
  s_heckleIdx++;
  if (s_wxMutex) xSemaphoreTake(s_wxMutex, portMAX_DELAY);
  if (s_wx.valid) {
    pickWeatherHeckle(s_wx, s_heckleIdx);
  } else if (WiFi.status() != WL_CONNECTED) {
    strncpy(s_wx.heckle, "NO WI-FI! STICK YOUR HEAD OUT THE DOOR!", sizeof(s_wx.heckle) - 1);
  } else {
    strncpy(s_wx.heckle, "WEATHER FETCH FAILED - TAP TO RETRY", sizeof(s_wx.heckle) - 1);
  }
  if (s_wxMutex) xSemaphoreGive(s_wxMutex);
}

void clockWeatherLoop(bool wifiConnected, bool otaActive) {
  if (!wifiConnected || otaActive) return;
  uint32_t now = millis();

  // 1. Start NTP sync once Wi-Fi connects (and re-sync every 6 hours)
  if (!s_ntpStarted || (now - s_lastNtpSyncMs > 6UL * 3600UL * 1000UL)) {
    configTzTime(kTzSpec, "pool.ntp.org", "time.nist.gov");
    s_ntpStarted = true;
    s_rtcSyncedFromNtp = false;
    s_lastNtpSyncMs = now;
    Serial.println("[NTP] Sync requested (America/New_York)");
  }

  // v1.6.3: latch the SNTP "completed" flag (it self-resets after being read).
  // Only a genuine NTP sync may overwrite the PCF85063 — previously the time
  // restored FROM the RTC at boot satisfied the check and was written straight
  // back, so a stale RTC (e.g. 2025-01-02) was never corrected.
  if (s_ntpStarted && sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
    s_ntpCompleted = true;
    s_rtcSyncedFromNtp = false;
  }

  // Write NTP time back to PCF85063 once synced
  if (s_ntpStarted && s_ntpCompleted && !s_rtcSyncedFromNtp) {
    time_t t = time(nullptr);
    struct tm chk = {};
    localtime_r(&t, &chk);
    if (t > 1700000000 && chk.tm_year + 1900 >= 2025) {
      struct tm localTm = {};
      localtime_r(&t, &localTm);
      if (pcf85063Write(localTm)) {
        Serial.printf("[RTC] Synced PCF85063 from NTP: %04d-%02d-%02d %02d:%02d:%02d\n",
                      localTm.tm_year + 1900, localTm.tm_mon + 1, localTm.tm_mday,
                      localTm.tm_hour, localTm.tm_min, localTm.tm_sec);
      }
      s_rtcSyncedFromNtp = true;
    }
  }

  // 2. Fetch weather on connect and every 15 minutes
  const uint32_t kIntervalMs = 15UL * 60UL * 1000UL;
  if (!s_wxTaskRunning) {
    if (s_lastWxAttemptMs == 0 || (now - s_lastWxAttemptMs >= kIntervalMs)) {
      clockWeatherRequestRefresh();
    }
  }
}

void clockWeatherGetClock(ClockData& out) {
  static const char* kDays[7]   = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
  static const char* kMonths[12]= { "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                    "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
  memset(&out, 0, sizeof(out));
  time_t t = time(nullptr);
  if (t < 1700000000) {
    out.valid = false;
    out.hour12 = 12;
    strncpy(out.dateLine, "SYNCING CLOCK...", sizeof(out.dateLine) - 1);
    return;
  }
  struct tm lt = {};
  localtime_r(&t, &lt);
  out.valid  = true;
  out.isPM   = (lt.tm_hour >= 12);
  int h12    = lt.tm_hour % 12;
  out.hour12 = (h12 == 0) ? 12 : (uint8_t)h12;
  out.minute = (uint8_t)lt.tm_min;
  out.second = (uint8_t)lt.tm_sec;
  snprintf(out.dateLine, sizeof(out.dateLine), "%s %s %d",
           kDays[lt.tm_wday % 7], kMonths[lt.tm_mon % 12], lt.tm_mday);
}

void clockWeatherGetWeather(WeatherData& out) {
  if (s_wxMutex) xSemaphoreTake(s_wxMutex, portMAX_DELAY);
  out = s_wx;
  if (s_wxMutex) xSemaphoreGive(s_wxMutex);
}
