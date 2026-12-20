#pragma once
#include <Arduino.h>

struct WeatherData {
  bool     valid;
  bool     fetching;
  float    tempF;
  float    feelsLikeF;
  float    highF;
  float    lowF;
  float    windMph;
  int      weatherCode;
  char     condition[28];
  char     heckle[64];
  uint32_t lastUpdateMs;
};

struct ClockData {
  bool     valid;
  uint8_t  hour12;     // 1..12
  uint8_t  minute;     // 0..59
  uint8_t  second;     // 0..59
  bool     isPM;
  char     dateLine[24]; // e.g. "FRI DEC 18"
};

void clockWeatherInit();
void clockWeatherLoop(bool wifiConnected, bool otaActive);
void clockWeatherRequestRefresh();
void clockWeatherNextHeckle();
void clockWeatherGetClock(ClockData& out);
void clockWeatherGetWeather(WeatherData& out);
