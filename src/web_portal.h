#pragma once
#include <Arduino.h>

// Implemented in main.cpp: queues a remote prank (water|horn|wrench|splat|cap)
void hotheadQueueRemotePrank(const String& type);

// Implemented in main.cpp: queues a v1.5 remote action (swap_hothead|swap_chill|fight|chill_chill|chill_munchies|chill_prank_*)
void hotheadQueueRemoteAction(const String& action);

// Implemented in main.cpp: updates on-screen OTA progress overlay
void hotheadOnOtaProgress(bool active, int percent, const char* status);

// Implemented in main.cpp: v1.6.4 Screaming Insult Alarm test / stop from the web portal
void hotheadQueueAlarmTest(int ch);
void hotheadQueueAlarmStop();

void   webPortalInit();
void   webPortalLoop();
void   webPortalStartAP();
void   webPortalStopAP();
bool   webPortalIsWifiConnected();
bool   webPortalIsApActive();
bool   webPortalIsOtaActive();
String webPortalGetUrl();
String webPortalGetStatusText();
