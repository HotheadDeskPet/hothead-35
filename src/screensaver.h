#pragma once
#include <Arduino.h>
#include <Arduino_GFX_Library.h>

// ============================================================================
// v1.6.3 Screensavers (landscape 480x320). All modes draw procedurally straight
// to the ST7796 using the face renderer's existing canvas as scratch space —
// NO new full-screen buffer is allocated.
//   0 = Hothead 3.5 Neon Sign (flagship)
//   1 = Stealth Desk Clock
//   2 = Bouncing Roster (DVD style)
//   3 = Shop Sparks / Garage Matrix
//   4 = Custom Uploaded Slideshow (/screensaver/*.rgb565 on microSD)
// ============================================================================

#define SS_MODE_COUNT 5
#define SS_DIR "/screensaver"

struct ScreensaverStatus {
  int  batteryPct;   // -1 unknown
  bool charging;
  bool wifi;
};

void screensaverInit(Arduino_GFX* display, Arduino_Canvas* scratchCanvas);

bool screensaverIsActive();
// mode < 0 -> use g_cfg.ssMode
void screensaverEnter(int mode, const ScreensaverStatus& st);
void screensaverExit();
void screensaverTick(uint32_t now, const ScreensaverStatus& st);

// Web portal: TEST SCREENSAVER button (optional unsaved style preview)
void screensaverQueueTest(int mode);
bool screensaverConsumeTest(int& mode);

// Uploaded slideshow images changed (upload/delete) -> rescan list
void screensaverNotifyImagesChanged();
