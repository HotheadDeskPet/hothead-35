#include "screensaver.h"
#include "board_pins.h"
#include "config_store.h"
#include "clock_weather.h"
#include <SD.h>
#include <math.h>

// ---------------------------------------------------------------------------
// Shared state (all tiny — no new framebuffers)
// ---------------------------------------------------------------------------
static Arduino_GFX*    s_lcd = nullptr;
static Arduino_Canvas* s_scr = nullptr;   // existing 480x320 face canvas (PSRAM) reused as scratch
static bool     s_active  = false;
static uint8_t  s_mode    = 0;
static uint32_t s_lastFrameMs = 0;
static ScreensaverStatus s_st = { -1, false, false };

static volatile bool s_testQueued = false;
static volatile int  s_testMode   = -1;
static bool s_imagesDirty = true;

static inline uint16_t C(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static inline uint8_t scl(uint8_t v, float k) {
  int x = (int)(v * k + 0.5f);
  return (uint8_t)(x > 255 ? 255 : (x < 0 ? 0 : x));
}
static inline uint16_t CK(uint8_t r, uint8_t g, uint8_t b, float k) {
  return C(scl(r, k), scl(g, k), scl(b, k));
}

// Push a rectangle of the scratch canvas to the LCD (dirty-rect update)
static void push(int x, int y, int w, int h) {
  if (!s_lcd || !s_scr) return;
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > SCREEN_W) w = SCREEN_W - x;
  if (y + h > SCREEN_H) h = SCREEN_H - y;
  if (w <= 0 || h <= 0) return;
  uint16_t* fb = s_scr->getFramebuffer();
  if (!fb) return;
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  for (int r = 0; r < h; r++) {
    s_lcd->draw16bitRGBBitmap(x, y + r, fb + (size_t)(y + r) * SCREEN_W + x, w, 1);
  }
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
}
static inline void pushAll() { push(0, 0, SCREEN_W, SCREEN_H); }

// ---------------------------------------------------------------------------
// Thick-stroke vector font (glyph box 10 wide x 16 tall, y down)
// Each glyph: n points; 0xFF,0xFF = pen up (start new stroke)
// ---------------------------------------------------------------------------
struct SSGlyph { char ch; uint8_t n; float p[72]; };
static const SSGlyph kGlyphs[] = {
  {'A', 6, {0,16, 5,0, 10,16, 0xFF,0xFF, 2,10, 8,10}},
  {'B', 26, {0, 0, 0, 16, 0xFF, 0xFF, 0, 0, 3, 0, 5.5, 0.3, 7.6, 1.1, 9, 2.4, 9.6, 3.9, 9.2, 5.4, 7.9, 6.7, 5.9, 7.6, 3.5, 8, 0, 8, 0xFF, 0xFF, 0, 8, 3, 8, 5.6, 8.3, 7.9, 9.1, 9.4, 10.4, 10, 11.9, 9.6, 13.4, 8.2, 14.7, 6.1, 15.6, 3.5, 16, 0, 16}},
  {'C', 8, {10,3, 7,0, 3,0, 0,3, 0,13, 3,16, 7,16, 10,13}},
  {'D', 16, {0, 0, 0, 16, 0xFF, 0xFF, 0, 0, 3.2, 0, 5.3, 0.4, 7.2, 1.5, 8.7, 3.3, 9.7, 5.5, 10, 8, 9.7, 10.5, 8.7, 12.7, 7.2, 14.5, 5.3, 15.6, 3.2, 16, 0, 16}},
  {'E', 7, {10,0, 0,0, 0,16, 10,16, 0xFF,0xFF, 0,8, 8,8}},
  {'F', 6, {10,0, 0,0, 0,16, 0xFF,0xFF, 0,8, 8,8}},
  {'G', 10, {10,3, 7,0, 3,0, 0,3, 0,13, 3,16, 7,16, 10,13, 10,9, 6,9}},
  {'H', 8, {0,0, 0,16, 0xFF,0xFF, 10,0, 10,16, 0xFF,0xFF, 0,8, 10,8}},
  {'I', 8, {2,0, 8,0, 0xFF,0xFF, 5,0, 5,16, 0xFF,0xFF, 2,16, 8,16}},
  {'J', 7, {3,0, 9,0, 0xFF,0xFF, 7,0, 7,13, 4,16, 1,14}},
  {'K', 8, {0,0, 0,16, 0xFF,0xFF, 10,0, 0,9, 0xFF,0xFF, 3,6, 10,16}},
  {'L', 3, {0,0, 0,16, 10,16}},
  {'M', 5, {0,16, 0,0, 5,9, 10,0, 10,16}},
  {'N', 4, {0,16, 0,0, 10,16, 10,0}},
  {'O', 19, {10, 8, 9.7, 10.7, 8.8, 13.1, 7.5, 14.9, 5.9, 15.9, 4.1, 15.9, 2.5, 14.9, 1.2, 13.1, 0.3, 10.7, 0, 8, 0.3, 5.3, 1.2, 2.9, 2.5, 1.1, 4.1, 0.1, 5.9, 0.1, 7.5, 1.1, 8.8, 2.9, 9.7, 5.3, 10, 8}},
  {'P', 14, {0, 16, 0, 0, 0xFF, 0xFF, 0, 0, 3, 0, 5.6, 0.3, 7.9, 1.3, 9.4, 2.7, 10, 4.3, 9.6, 6, 8.2, 7.5, 6.1, 8.5, 3.5, 9, 0, 9}},
  {'Q', 22, {10, 8, 9.7, 10.7, 8.8, 13.1, 7.5, 14.9, 5.9, 15.9, 4.1, 15.9, 2.5, 14.9, 1.2, 13.1, 0.3, 10.7, 0, 8, 0.3, 5.3, 1.2, 2.9, 2.5, 1.1, 4.1, 0.1, 5.9, 0.1, 7.5, 1.1, 8.8, 2.9, 9.7, 5.3, 10, 8, 0xFF, 0xFF, 6.2, 11.5, 10, 16}},
  {'R', 17, {0, 16, 0, 0, 0xFF, 0xFF, 0, 0, 3, 0, 5.6, 0.3, 7.9, 1.3, 9.4, 2.7, 10, 4.3, 9.6, 6, 8.2, 7.5, 6.1, 8.5, 3.5, 9, 0, 9, 0xFF, 0xFF, 4.5, 9, 10, 16}},
  {'S', 12, {10,3, 7,0, 3,0, 0,3, 0,5, 3,8, 7,8, 10,11, 10,13, 7,16, 3,16, 0,13}},
  {'T', 5, {0,0, 10,0, 0xFF,0xFF, 5,0, 5,16}},
  {'U', 6, {0,0, 0,12, 3,16, 7,16, 10,12, 10,0}},
  {'V', 3, {0,0, 5,16, 10,0}},
  {'W', 5, {0,0, 2,16, 5,6, 8,16, 10,0}},
  {'X', 5, {0,0, 10,16, 0xFF,0xFF, 10,0, 0,16}},
  {'Y', 6, {0,0, 5,8, 10,0, 0xFF,0xFF, 5,8, 5,16}},
  {'Z', 4, {0,0, 10,0, 0,16, 10,16}},
  {'0', 19, {10, 8, 9.7, 10.7, 8.8, 13.1, 7.5, 14.9, 5.9, 15.9, 4.1, 15.9, 2.5, 14.9, 1.2, 13.1, 0.3, 10.7, 0, 8, 0.3, 5.3, 1.2, 2.9, 2.5, 1.1, 4.1, 0.1, 5.9, 0.1, 7.5, 1.1, 8.8, 2.9, 9.7, 5.3, 10, 8}},
  {'1', 6, {2,4, 5,0, 5,16, 0xFF,0xFF, 2,16, 8,16}},
  {'2', 7, {0,4, 3,0, 7,0, 10,4, 9,7, 0,16, 10,16}},
  {'3', 13, {0,3, 3,0, 7,0, 10,3, 7,8, 4,8, 0xFF,0xFF, 7,8, 10,11, 10,13, 7,16, 3,16, 0,13}},
  {'4', 4, {7,16, 7,0, 0,11, 10,11}},
  {'5', 9, {10,0, 1,0, 0,7, 6,7, 10,10, 10,13, 7,16, 2,16, 0,14}},
  {'6', 11, {9,1, 5,0, 1,4, 0,10, 0,13, 3,16, 7,16, 10,13, 10,10, 7,7, 0,8}},
  {'7', 3, {0,0, 10,0, 3,16}},
  {'8', 23, {9.6, 4, 8.7, 6.4, 6.4, 7.8, 3.6, 7.8, 1.3, 6.4, 0.4, 4, 1.3, 1.6, 3.6, 0.2, 6.4, 0.2, 8.7, 1.6, 9.6, 4, 0xFF, 0xFF, 10, 12, 9, 14.4, 6.5, 15.8, 3.5, 15.8, 1, 14.4, 0, 12, 1, 9.6, 3.5, 8.2, 6.5, 8.2, 9, 9.6, 10, 12}},
  {'9', 11, {10,8, 3,9, 0,6, 0,3, 3,0, 7,0, 10,3, 10,6, 9,12, 5,16, 1,15}},
  {':', 5, {5,5, 5,6, 0xFF,0xFF, 5,11, 5,12}},
  {'.', 2, {5,15, 5,16}},
  {'-', 2, {2,8, 8,8}},
  {'%', 8, {0,16, 10,0, 0xFF,0xFF, 1,1, 3,1, 3,4, 1,4, 1,1}},
};
static const SSGlyph* findGlyph(char ch) {
  if (ch >= 'a' && ch <= 'z') ch = ch - 'a' + 'A';
  for (size_t i = 0; i < sizeof(kGlyphs) / sizeof(kGlyphs[0]); i++) {
    if (kGlyphs[i].ch == ch) return &kGlyphs[i];
  }
  return nullptr;
}

static void thickSeg(float x0, float y0, float x1, float y1, float thick, uint16_t col) {
  float dx = x1 - x0, dy = y1 - y0;
  float len = sqrtf(dx * dx + dy * dy);
  float nx = 0, ny = 0;
  if (len > 0.01f) { nx = -dy / len; ny = dx / len; }
  int n = (int)(thick / 2.0f * 2.0f);   // number of half-steps each side
  s_scr->drawLine((int)lroundf(x0), (int)lroundf(y0), (int)lroundf(x1), (int)lroundf(y1), col);
  for (int i = 1; i <= n; i++) {
    float o = i * 0.5f;
    if (o > thick / 2.0f) break;
    s_scr->drawLine((int)lroundf(x0 + nx * o), (int)lroundf(y0 + ny * o), (int)lroundf(x1 + nx * o), (int)lroundf(y1 + ny * o), col);
    s_scr->drawLine((int)lroundf(x0 - nx * o), (int)lroundf(y0 - ny * o), (int)lroundf(x1 - nx * o), (int)lroundf(y1 - ny * o), col);
  }
  // round caps / joints
  int r = (int)(thick / 2.0f);
  if (r >= 1) {
    s_scr->fillCircle((int)lroundf(x0), (int)lroundf(y0), r, col);
    s_scr->fillCircle((int)lroundf(x1), (int)lroundf(y1), r, col);
  }
}

// Draw one vector glyph. adv = horizontal advance px, gh = glyph height px.
static void drawGlyphStroke(const SSGlyph* g, float x, float y, float adv, float gh, float thick, uint16_t col) {
  float sx = adv * 0.70f / 10.0f;
  float gx = x + adv * 0.15f;
  float sy = gh / 16.0f;
  bool pen = false;
  float px = 0, py = 0;
  bool drewAny = false;
  for (int i = 0; i < g->n; i++) {
    float a = g->p[i * 2], b = g->p[i * 2 + 1];
    if (a > 200.0f) { pen = false; continue; }
    float cx = gx + a * sx;
    float cy = y + b * sy;
    if (pen) { thickSeg(px, py, cx, cy, thick, col); drewAny = true; }
    px = cx; py = cy; pen = true;
  }
  if (!drewAny) {
    int r = max(1, (int)(thick / 2.0f));
    s_scr->fillCircle((int)lroundf(px), (int)lroundf(py), r, col);
  }
}

static inline float textWidth(const char* s, float adv) { return strlen(s) * adv; }

static void strokeText(const char* s, float x, float y, float adv, float gh, float thick, uint16_t col) {
  for (; *s; s++, x += adv) {
    const SSGlyph* g = findGlyph(*s);
    if (g) drawGlyphStroke(g, x, y, adv, gh, thick, col);
  }
}

// ---------------------------------------------------------------------------
// Brick wall background
// ---------------------------------------------------------------------------
static const uint16_t kBrickTones[] = {
  C(52, 32, 27), C(60, 37, 31), C(44, 28, 24), C(56, 35, 29), C(40, 25, 22), C(64, 40, 33)
};
static void drawBricksRect(int rx, int ry, int rw, int rh) {
  if (rx < 0) { rw += rx; rx = 0; }
  if (ry < 0) { rh += ry; ry = 0; }
  if (rx + rw > SCREEN_W) rw = SCREEN_W - rx;
  if (ry + rh > SCREEN_H) rh = SCREEN_H - ry;
  if (rw <= 0 || rh <= 0) return;
  s_scr->fillRect(rx, ry, rw, rh, C(22, 17, 16)); // mortar
  const int bw = 58, bh = 19, m = 2;
  int row0 = ry / bh, row1 = (ry + rh - 1) / bh;
  for (int row = row0; row <= row1; row++) {
    int y0 = row * bh;
    int off = (row & 1) ? bw / 2 : 0;
    int col0 = (int)floorf((float)(rx - off) / bw), col1 = (int)floorf((float)(rx + rw - 1 - off) / bw);
    for (int col = col0; col <= col1; col++) {
      int x0 = col * bw + off;
      uint32_t hsh = (uint32_t)(row * 73856093) ^ (uint32_t)(col * 19349663);
      hsh ^= hsh >> 7;
      uint16_t tone = kBrickTones[hsh % 6];
      int bx = x0 + m, by = y0 + m, bwid = bw - m, bhei = bh - m;
      int cx0 = max(bx, rx), cy0 = max(by, ry);
      int cx1 = min(bx + bwid, rx + rw), cy1 = min(by + bhei, ry + rh);
      if (cx1 > cx0 && cy1 > cy0) s_scr->fillRect(cx0, cy0, cx1 - cx0, cy1 - cy0, tone);
      if (by >= ry && by < ry + rh && cx1 > cx0) {
        uint8_t rr = ((tone >> 11) & 0x1F) << 3, gg = ((tone >> 5) & 0x3F) << 2, bb = (tone & 0x1F) << 3;
        s_scr->drawFastHLine(cx0, by, cx1 - cx0, C(scl(rr, 1.3f), scl(gg, 1.3f), scl(bb, 1.3f)));
      }
    }
  }
  // vignette near screen edges
  uint16_t* fb = s_scr->getFramebuffer();
  for (int y = ry; y < ry + rh; y++) {
    for (int x = rx; x < rx + rw; x++) {
      int d = min(min(x, SCREEN_W - 1 - x), min(y, SCREEN_H - 1 - y));
      if (d < 22 && (d < 10 || ((x + y) & 1))) {
        uint16_t* p = fb + (size_t)y * SCREEN_W + x;
        *p = (uint16_t)((*p >> 1) & 0x7BEF);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Clock helpers
// ---------------------------------------------------------------------------
static void getClockStrings(char* tbuf, size_t tn, char* dbuf, size_t dn, int& minuteKey) {
  ClockData cd;
  clockWeatherGetClock(cd);
  if (!cd.valid) {
    snprintf(tbuf, tn, "--:--");
    snprintf(dbuf, dn, "SYNCING");
    minuteKey = -1;
    return;
  }
  snprintf(tbuf, tn, "%u:%02u %s", cd.hour12, cd.minute, cd.isPM ? "PM" : "AM");
  snprintf(dbuf, dn, "%s", cd.dateLine);
  minuteKey = cd.hour12 * 60 + cd.minute + (cd.isPM ? 720 : 0);
}

static int statusKey() {
  return (s_st.batteryPct + 1) * 4 + (s_st.charging ? 2 : 0) + (s_st.wifi ? 1 : 0);
}

static void batteryText(char* b, size_t n) {
  if (s_st.batteryPct >= 0) snprintf(b, n, "%s%d%%", s_st.charging ? "CHG " : "BAT ", s_st.batteryPct);
  else snprintf(b, n, "USB PWR");
}

// small GLCD status text + wifi dot. rightAlign: x is right edge, else x is left edge
static void drawStatusSmall(int x, int y, bool rightAlign, uint16_t txt) {
  char b[24];
  batteryText(b, sizeof(b));
  s_scr->setFont((const GFXfont*)nullptr);
  s_scr->setTextSize(1);
  s_scr->setTextColor(txt);
  int tw = (int)strlen(b) * 6;
  int lx = rightAlign ? x - tw - 12 : x;
  s_scr->setCursor(lx, y);
  s_scr->print(b);
  s_scr->fillCircle(lx + tw + 7, y + 3, 3, s_st.wifi ? C(60, 220, 120) : C(110, 60, 60));
}

// ===========================================================================
// MODE 0 — Hothead 3.5 Neon Sign
// ===========================================================================
static const int NB_X = 9, NB_Y = 9, NB_W = 462, NB_H = 302, NB_R = 22;   // outer neon border tube
static const int IN_X = 20, IN_Y = 20, IN_W = 440, IN_H = 280, IN_R = 15;  // inner thin neon line

// Title geometry
// v1.6.3 rev2: clock/date removed from Mode 0; elements re-spaced vertically.
static const float T1_Y = 104, T1_ADV = 40, T1_H = 40;   // "HOTHEAD"
static const float T2_Y = 158, T2_ADV = 44, T2_H = 40;   // "3.5"
static const float SB_Y = 216, SB_ADV = 18, SB_H = 21;   // "DESK • PET"
static const float ES_Y = 252, ES_ADV = 17, ES_H = 17;   // "OPEN SOURCE"
static const int   ST_Y = 286;                           // status line

static void neonRoundRect(int x, int y, int w, int h, int r, float glow, bool dimAll) {
  float g = dimAll ? glow * 0.3f : glow;
  s_scr->drawRoundRect(x - 5, y - 5, w + 10, h + 10, r + 5, CK(60, 3, 4, 0.5f + 0.5f * g));
  s_scr->drawRoundRect(x - 4, y - 4, w + 8, h + 8, r + 4, CK(95, 5, 6, 0.5f + 0.5f * g));
  s_scr->drawRoundRect(x - 3, y - 3, w + 6, h + 6, r + 3, CK(135, 7, 8, 0.55f + 0.45f * g));
  s_scr->drawRoundRect(x - 2, y - 2, w + 4, h + 4, r + 2, CK(180, 12, 14, 0.6f + 0.4f * g));
  s_scr->drawRoundRect(x - 1, y - 1, w + 2, h + 2, r + 1, CK(225, 22, 28, 0.7f + 0.3f * g));
  s_scr->drawRoundRect(x, y, w, h, r, dimAll ? C(140, 18, 24) : C(255, 36, 40));
  s_scr->drawRoundRect(x + 1, y + 1, w - 2, h - 2, r - 1, dimAll ? C(110, 16, 22) : C(255, 130, 135));
  s_scr->drawRoundRect(x + 2, y + 2, w - 4, h - 4, r - 2, CK(130, 8, 10, 0.6f + 0.4f * g));
}

static void drawInnerLine(float glow) {
  s_scr->drawRoundRect(IN_X - 1, IN_Y - 1, IN_W + 2, IN_H + 2, IN_R + 1, CK(120, 8, 10, 0.6f + 0.4f * glow));
  s_scr->drawRoundRect(IN_X, IN_Y, IN_W, IN_H, IN_R, C(255, 70, 70));
  s_scr->drawRoundRect(IN_X + 1, IN_Y + 1, IN_W - 2, IN_H - 2, IN_R - 1, CK(110, 8, 10, 0.6f + 0.4f * glow));
}

static void drawBrackets() {
  const uint16_t metal = C(125, 125, 132), dark = C(48, 48, 54), hi = C(210, 210, 220);
  const int bx[4] = { 31, 449, 31, 449 };
  const int by[4] = { 31, 31, 289, 289 };
  for (int i = 0; i < 4; i++) {
    s_scr->fillRoundRect(bx[i] - 6, by[i] - 6, 13, 13, 3, dark);
    s_scr->drawRoundRect(bx[i] - 6, by[i] - 6, 13, 13, 3, metal);
    s_scr->fillCircle(bx[i], by[i], 3, metal);
    s_scr->drawPixel(bx[i] - 1, by[i] - 1, hi);
  }
}

// One wrench in local coordinates (v axis = handle, open jaw at top v<0, ring at bottom v>0),
// rotated by angDeg around (cx,cy). u mirrored by flip so the two jaws open outward.
static const float EMB_SCALE = 1.22f;
static void drawWrenchShape(float cx, float cy, float angDeg, float flip, float glow, bool dim) {
  float a = angDeg * 0.0174533f;
  float ca = cosf(a), sa = sinf(a);
  auto px = [&](float u, float v) { u *= EMB_SCALE; v *= EMB_SCALE; return cx + (u * flip) * ca - v * sa; };
  auto py = [&](float u, float v) { u *= EMB_SCALE; v *= EMB_SCALE; return cy + (u * flip) * sa + v * ca; };
  auto seg = [&](float u0, float v0, float u1, float v1, float th, uint16_t col) {
    thickSeg(px(u0, v0), py(u0, v0), px(u1, v1), py(u1, v1), th, col);
  };
  auto ring = [&](float u, float v, float rad, uint16_t col) {
    int x = (int)lroundf(px(u, v)), y = (int)lroundf(py(u, v));
    rad *= EMB_SCALE;
    int r0 = (int)lroundf(rad), ri = (int)lroundf(rad - 2.6f * EMB_SCALE);
    s_scr->fillCircle(x, y, r0, col);
    if (ri > 0) s_scr->fillCircle(x, y, ri, C(30, 22, 20));
  };
  struct Pass { float add; uint8_t r, g, b; float k; };
  const Pass passes[3] = {
    { 5.0f, 30, 100, 190, 0.45f },
    { 2.2f, 110, 195, 255, 0.85f },
    { 0.0f, 230, 246, 255, 1.0f },
  };
  for (int p = 0; p < 3; p++) {
    float ad = passes[p].add * EMB_SCALE;
    float k = passes[p].k * (p < 2 ? (0.6f + 0.4f * glow) : 1.0f);
    if (dim) k *= 0.35f;
    uint16_t col = CK(passes[p].r, passes[p].g, passes[p].b, k);
    seg(0, -16, 0, 21, 4.2f + ad, col);
    ring(0, 26, 6.2f + ad * 0.5f, col);
    seg(0, -16, 0, -21, 5.0f + ad, col);
    seg(-6.5f, -20.5f, 6.0f, -20.5f, 3.4f + ad, col);
    seg(-6.5f, -20.5f, -8.5f, -30.0f, 3.2f + ad, col);
    seg(6.0f, -20.5f, 4.0f, -30.0f, 3.2f + ad, col);
  }
}

static void drawEmblem(float glow, int dimWrench) {
  const float cx = 240, cy = 62;
  drawWrenchShape(cx, cy, 38, 1.0f, glow, dimWrench == 1);
  drawWrenchShape(cx, cy, -38, -1.0f, glow, dimWrench == 2);
  // hex nut in the middle
  const int R = 10;
  int hx[6], hy[6];
  for (int i = 0; i < 6; i++) {
    float a = (60.0f * i) * 0.0174533f;
    hx[i] = (int)lroundf(cx + R * cosf(a));
    hy[i] = (int)lroundf(cy + R * sinf(a));
  }
  for (int i = 0; i < 6; i++) {
    int j = (i + 1) % 6;
    s_scr->fillTriangle((int)cx, (int)cy, hx[i], hy[i], hx[j], hy[j], C(70, 42, 20));
  }
  uint16_t halo = CK(230, 120, 30, 0.6f + 0.4f * glow);
  for (int i = 0; i < 6; i++) {
    int j = (i + 1) % 6;
    s_scr->drawLine(hx[i], hy[i], hx[j], hy[j], halo);
    // outer glow
    float ox = (hx[i] + hx[j]) / 2.0f - cx, oy = (hy[i] + hy[j]) / 2.0f - cy;
    float ol = sqrtf(ox * ox + oy * oy);
    if (ol > 0) { ox = ox / ol * 2; oy = oy / ol * 2; }
    s_scr->drawLine((int)(hx[i] + ox), (int)(hy[i] + oy), (int)(hx[j] + ox), (int)(hy[j] + oy), CK(150, 60, 10, 0.5f + 0.5f * glow));
  }
  for (int i = 0; i < 6; i++) {
    int j = (i + 1) % 6;
    s_scr->drawLine(hx[i], hy[i], hx[j], hy[j], C(255, 205, 110));
  }
  s_scr->fillCircle((int)cx, (int)cy, 3, C(40, 26, 16));
}

struct NeonStyle { uint8_t hr, hg, hb; uint8_t tr, tg, tb; uint8_t cr, cg, cb; };
static const NeonStyle kNeonRed   = { 170, 10, 12, 255, 40, 44, 255, 200, 200 };
static const NeonStyle kNeonIce   = { 25, 90, 180, 140, 215, 255, 235, 250, 255 };
static const NeonStyle kNeonAmber = { 180, 90, 10, 255, 175, 55, 255, 238, 195 };

// Neon text; flickerIdx = index of char to dim (-1 none). thick scales with size.
static void neonText(const char* s, float x, float y, float adv, float gh, const NeonStyle& st,
                     float glow, int flickerIdx) {
  float k = 0.55f + 0.45f * glow;
  static const int8_t offs[8][2] = { {-3,0},{3,0},{0,-3},{0,3},{-2,-2},{2,-2},{-2,2},{2,2} };
  float tube = gh >= 28 ? 3.6f : (gh >= 16 ? 2.6f : 2.0f);
  int idx = 0;
  for (const char* p = s; *p; p++, idx++) {
    const SSGlyph* g = findGlyph(*p);
    float gx = x + idx * adv;
    if (!g) continue;
    bool dim = (idx == flickerIdx);
    float kk = dim ? 0.22f : k;
    uint16_t halo1 = CK(st.hr, st.hg, st.hb, kk * 0.5f);
    uint16_t halo2 = CK(st.hr, st.hg, st.hb, kk * 0.95f);
    for (int o = 0; o < 8; o++) drawGlyphStroke(g, gx + offs[o][0], y + offs[o][1], adv, gh, tube + 3.0f, halo1);
    for (int o = 0; o < 4; o++) drawGlyphStroke(g, gx + offs[o][0] * 0.5f, y + offs[o][1] * 0.5f, adv, gh, tube + 1.5f, halo2);
    drawGlyphStroke(g, gx, y, adv, gh, tube, dim ? CK(st.tr, st.tg, st.tb, 0.35f) : C(st.tr, st.tg, st.tb));
    drawGlyphStroke(g, gx, y, adv, gh, max(1.0f, tube - 2.0f), dim ? CK(st.cr, st.cg, st.cb, 0.35f) : C(st.cr, st.cg, st.cb));
  }
}

static void neonTextCentered(const char* s, float y, float adv, float gh, const NeonStyle& st, float glow, int flickerIdx) {
  neonText(s, (SCREEN_W - textWidth(s, adv)) / 2.0f, y, adv, gh, st, glow, flickerIdx);
}

static void drawNeonTitle(float glow, int flick) {
  // Title letters: "HOTHEAD" = idx 0..6, "3.5" = idx 7..9; 10 = border, 11/12 = emblem
  int f1 = (flick >= 0 && flick < 7) ? flick : -1;
  int f2 = (flick >= 7 && flick < 10) ? flick - 7 : -1;
  neonTextCentered("HOTHEAD", T1_Y, T1_ADV, T1_H, kNeonRed, glow, f1);
  neonTextCentered("3.5", T2_Y, T2_ADV, T2_H, kNeonRed, glow, f2);
}

static void drawSubBanner(float glow) {
  const char* a = "DESK";
  const char* b = "PET";
  float wa = textWidth(a, SB_ADV), wb = textWidth(b, SB_ADV);
  float gap = 24;
  float x = (SCREEN_W - (wa + gap + wb)) / 2.0f;
  neonText(a, x, SB_Y, SB_ADV, SB_H, kNeonIce, glow, -1);
  int bx = (int)lroundf(x + wa + gap / 2.0f), by = (int)(SB_Y + SB_H / 2);
  s_scr->fillCircle(bx, by, 5, CK(180, 90, 10, 0.45f + 0.3f * glow));
  s_scr->fillCircle(bx, by, 3, C(255, 180, 60));
  s_scr->fillCircle(bx, by, 1, C(255, 240, 210));
  neonText(b, x + wa + gap, SB_Y, SB_ADV, SB_H, kNeonIce, glow, -1);
  // small divider lines flanking the banner
  uint16_t dv = CK(255, 60, 60, 0.8f);
  s_scr->drawFastHLine(60, by, 60, dv);
  s_scr->drawFastHLine(SCREEN_W - 120, by, 60, dv);
}

static int s_lastStatusKey = -999;

static void drawNeonStatus() {
  drawStatusSmall(SCREEN_W / 2, ST_Y, false, C(150, 140, 135));
  // center it: compute width
  char b[24]; batteryText(b, sizeof(b));
  int tw = (int)strlen(b) * 6 + 12;
  drawBricksRect(SCREEN_W / 2 - 60, ST_Y - 2, 120, 11);
  drawStatusSmall(SCREEN_W / 2 - tw / 2, ST_Y, false, C(150, 140, 135));
  s_lastStatusKey = statusKey();
}

// Mode 0 animation state
static int      s_flickTarget = -1;   // 0..9 title letters, 10 = border, 11/12 = emblem
static uint32_t s_flickUntil = 0;
static uint32_t s_nextFlickMs = 0;
static int      s_lastGlowStep = -1;

static void redrawBorderStrips(float glow, bool dim) {
  // restore bricks in the border band then redraw border + inner line + brackets
  const int band = 30;
  drawBricksRect(0, 0, SCREEN_W, band);
  drawBricksRect(0, SCREEN_H - band, SCREEN_W, band);
  drawBricksRect(0, band, band, SCREEN_H - 2 * band);
  drawBricksRect(SCREEN_W - band, band, band, SCREEN_H - 2 * band);
  neonRoundRect(NB_X, NB_Y, NB_W, NB_H, NB_R, glow, dim);
  drawInnerLine(glow);
  drawBrackets();
  push(0, 0, SCREEN_W, band);
  push(0, SCREEN_H - band, SCREEN_W, band);
  push(0, band, band, SCREEN_H - 2 * band);
  push(SCREEN_W - band, band, band, SCREEN_H - 2 * band);
}

static void redrawEmblem(float glow, int dimW) {
  drawBricksRect(186, 22, 108, 78);
  drawEmblem(glow, dimW);
  push(186, 22, 108, 78);
}

static void redrawTitle(float glow, int flick) {
  drawBricksRect(60, (int)T1_Y - 6, 360, (int)(T2_Y + T2_H + 6 - (T1_Y - 6)));
  drawNeonTitle(glow, flick);
  push(60, (int)T1_Y - 6, 360, (int)(T2_Y + T2_H + 6 - (T1_Y - 6)));
}

static void enterNeon(uint32_t now) {
  drawBricksRect(0, 0, SCREEN_W, SCREEN_H);
  neonRoundRect(NB_X, NB_Y, NB_W, NB_H, NB_R, 1.0f, false);
  drawInnerLine(1.0f);
  drawBrackets();
  drawEmblem(1.0f, 0);
  drawNeonTitle(1.0f, -1);
  drawSubBanner(1.0f);
  neonTextCentered("OPEN SOURCE", ES_Y, ES_ADV, ES_H, kNeonAmber, 1.0f, -1);
  drawNeonStatus();
  pushAll();
  s_flickTarget = -1;
  s_nextFlickMs = now + 5000 + (esp_random() % 6000);
  s_lastGlowStep = -1;
}

static void tickNeon(uint32_t now) {
  // breathing glow ~5 s period, quantized to 12 steps
  float ph = (now % 5000) / 5000.0f * 6.2832f;
  float glow = 0.5f + 0.5f * (0.5f + 0.5f * sinf(ph));   // 0.5 .. 1.0
  int step = (int)(glow * 12.0f);
  bool borderDim = (s_flickTarget == 10 && now < s_flickUntil);

  // flicker scheduling
  if (s_flickTarget >= 0 && now >= s_flickUntil) {
    int t = s_flickTarget;
    s_flickTarget = -1;
    if (t == 10) redrawBorderStrips(glow, false);
    else if (t >= 11) redrawEmblem(glow, 0);
    else redrawTitle(glow, -1);
    s_nextFlickMs = now + 6000 + (esp_random() % 8000);
    s_lastGlowStep = step;
  } else if (s_flickTarget < 0 && now >= s_nextFlickMs) {
    uint32_t r = esp_random() % 10;
    s_flickTarget = (r < 6) ? (int)(esp_random() % 10) : (r < 8 ? 10 : 11 + (int)(esp_random() % 2));
    s_flickUntil = now + 90 + (esp_random() % 160);
    if (s_flickTarget == 10) redrawBorderStrips(glow, true);
    else if (s_flickTarget >= 11) redrawEmblem(glow, s_flickTarget - 10);
    else redrawTitle(glow, s_flickTarget);
    // occasional double buzz
    if ((esp_random() % 3) == 0) s_flickUntil += 120;
  }

  if (step != s_lastGlowStep && s_flickTarget != 10) {
    s_lastGlowStep = step;
    redrawBorderStrips(glow, borderDim);
    if (s_flickTarget < 11) redrawEmblem(glow, 0);
  }

  if (statusKey() != s_lastStatusKey) drawNeonStatus(), push(SCREEN_W / 2 - 60, ST_Y - 2, 120, 11);
}

// ===========================================================================
// MODE 1 — Stealth Desk Clock (pure black, oversized dim digits)
// ===========================================================================
static int s_lastMinute1 = -999, s_lastStatus1 = -999;
static const float S1_ADV = 62, S1_H = 110, S1_Y = 78;

static void drawStealthAll() {
  char t[16], d[24]; int mk;
  getClockStrings(t, sizeof(t), d, sizeof(d), mk);
  s_lastMinute1 = mk;
  s_scr->fillScreen(C(0, 0, 0));
  // split time and AM/PM so AM/PM can be smaller
  char hm[8] = "", ap[4] = "";
  const char* sp = strchr(t, ' ');
  if (sp) { size_t n = sp - t; if (n > 7) n = 7; memcpy(hm, t, n); hm[n] = 0; strncpy(ap, sp + 1, 3); }
  else strncpy(hm, t, 7);
  float w = textWidth(hm, S1_ADV);
  float x = (SCREEN_W - w) / 2.0f - 14;
  // subtle halo
  strokeText(hm, x - 2, S1_Y, S1_ADV, S1_H, 9.0f, C(40, 6, 6));
  strokeText(hm, x + 2, S1_Y, S1_ADV, S1_H, 9.0f, C(40, 6, 6));
  strokeText(hm, x, S1_Y - 2, S1_ADV, S1_H, 9.0f, C(40, 6, 6));
  strokeText(hm, x, S1_Y + 2, S1_ADV, S1_H, 9.0f, C(40, 6, 6));
  strokeText(hm, x, S1_Y, S1_ADV, S1_H, 7.0f, C(215, 40, 36));
  strokeText(hm, x, S1_Y, S1_ADV, S1_H, 2.5f, C(255, 120, 105));
  if (ap[0]) {
    strokeText(ap, x + w + 8, S1_Y + S1_H - 30, 18, 24, 3.0f, C(230, 150, 60));
  }
  // date
  float dw = textWidth(d, 20);
  strokeText(d, (SCREEN_W - dw) / 2.0f, 214, 20, 26, 3.0f, C(200, 200, 205));
  // thin red accent line
  s_scr->drawFastHLine(150, 204, 180, C(120, 20, 20));
  s_scr->drawFastHLine(150, 252, 180, C(120, 20, 20));
  // status bottom center
  char b[24]; batteryText(b, sizeof(b));
  int tw = (int)strlen(b) * 6 + 12;
  drawStatusSmall(SCREEN_W / 2 - tw / 2, 284, false, C(110, 110, 115));
  s_lastStatus1 = statusKey();
  pushAll();
}

static void tickStealth() {
  char t[16], d[24]; int mk;
  getClockStrings(t, sizeof(t), d, sizeof(d), mk);
  if (mk != s_lastMinute1 || statusKey() != s_lastStatus1) drawStealthAll();
}

// ===========================================================================
// MODE 2 — Bouncing Roster (DVD style)
// ===========================================================================
static const int B2_W = 228, B2_H = 64;   // wide enough for "HOTHEAD" (ends ~x+214) + right margin
static float s_b2x, s_b2y, s_b2vx, s_b2vy;
static int   s_b2px, s_b2py;
static uint8_t s_b2Color = 0;
static int s_lastMinute2 = -999;
static const uint8_t kB2Colors[6][3] = {
  {255, 50, 50}, {60, 200, 255}, {255, 180, 50}, {80, 240, 120}, {230, 90, 255}, {255, 255, 255}
};

static void drawBadge(int x, int y) {
  const uint8_t* c = kB2Colors[s_b2Color % 6];
  s_scr->fillRoundRect(x, y, B2_W, B2_H, 12, C(8, 8, 10));
  s_scr->drawRoundRect(x - 2, y - 2, B2_W + 4, B2_H + 4, 14, CK(c[0], c[1], c[2], 0.25f));
  s_scr->drawRoundRect(x - 1, y - 1, B2_W + 2, B2_H + 2, 13, CK(c[0], c[1], c[2], 0.55f));
  s_scr->drawRoundRect(x, y, B2_W, B2_H, 12, C(c[0], c[1], c[2]));
  s_scr->drawRoundRect(x + 1, y + 1, B2_W - 2, B2_H - 2, 11, CK(c[0], c[1], c[2], 0.7f));
  // crossed-wrench mini mark
  s_scr->drawLine(x + 20, y + 18, x + 36, y + 46, C(200, 230, 255));
  s_scr->drawLine(x + 21, y + 18, x + 37, y + 46, C(200, 230, 255));
  s_scr->drawLine(x + 36, y + 18, x + 20, y + 46, C(200, 230, 255));
  s_scr->drawLine(x + 37, y + 18, x + 21, y + 46, C(200, 230, 255));
  const char* a = "HOTHEAD";
  const char* b = "3.5";
  strokeText(a, x + 48, y + 8, 24, 22, 3.0f, C(255, 255, 255));
  strokeText(b, x + 48, y + 36, 15, 18, 2.4f, CK(c[0], c[1], c[2], 1.0f));
}

static void drawCornerClock2(bool force) {
  char t[16], d[24]; int mk;
  getClockStrings(t, sizeof(t), d, sizeof(d), mk);
  if (!force && mk == s_lastMinute2) return;
  s_lastMinute2 = mk;
  s_scr->fillRect(SCREEN_W - 150, 6, 146, 14, C(0, 0, 0));
  s_scr->setFont((const GFXfont*)nullptr);
  s_scr->setTextSize(1);
  s_scr->setTextColor(C(120, 120, 128));
  char line[40];
  snprintf(line, sizeof(line), "%s  %s", t, d);
  int w = (int)strlen(line) * 6;
  s_scr->setCursor(SCREEN_W - 8 - w, 9);
  s_scr->print(line);
  push(SCREEN_W - 150, 6, 146, 14);
}

static void enterBounce() {
  s_scr->fillScreen(C(0, 0, 0));
  s_b2x = 40 + (esp_random() % 200);
  s_b2y = 40 + (esp_random() % 180);
  s_b2vx = 2.6f; s_b2vy = 2.1f;
  s_b2Color = 0;
  s_b2px = (int)s_b2x; s_b2py = (int)s_b2y;
  drawBadge(s_b2px, s_b2py);
  pushAll();
  drawCornerClock2(true);
}

static void tickBounce(uint32_t now) {
  (void)now;
  s_b2x += s_b2vx; s_b2y += s_b2vy;
  bool bounced = false;
  if (s_b2x <= 3) { s_b2x = 3; s_b2vx = fabsf(s_b2vx); bounced = true; }
  if (s_b2x + B2_W >= SCREEN_W - 3) { s_b2x = SCREEN_W - 3 - B2_W; s_b2vx = -fabsf(s_b2vx); bounced = true; }
  if (s_b2y <= 3) { s_b2y = 3; s_b2vy = fabsf(s_b2vy); bounced = true; }
  if (s_b2y + B2_H >= SCREEN_H - 3) { s_b2y = SCREEN_H - 3 - B2_H; s_b2vy = -fabsf(s_b2vy); bounced = true; }
  if (bounced) s_b2Color = (s_b2Color + 1 + (esp_random() % 2)) % 6;
  int nx = (int)s_b2x, ny = (int)s_b2y;
  if (nx == s_b2px && ny == s_b2py && !bounced) return;
  // erase old badge
  s_scr->fillRect(s_b2px - 3, s_b2py - 3, B2_W + 6, B2_H + 6, C(0, 0, 0));
  drawBadge(nx, ny);
  int ux0 = min(s_b2px, nx) - 3, uy0 = min(s_b2py, ny) - 3;
  int ux1 = max(s_b2px, nx) + B2_W + 3, uy1 = max(s_b2py, ny) + B2_H + 3;
  s_b2px = nx; s_b2py = ny;
  push(ux0, uy0, ux1 - ux0, uy1 - uy0);
  drawCornerClock2(false);
}

// ===========================================================================
// MODE 3 — Shop Sparks / Garage Matrix
// ===========================================================================
#define SPK_N 46
struct Spark { float x, y, vy, len; uint8_t tone; };
static Spark s_spk[SPK_N];
static int s_lastMinute3 = -999;

static void sparkColor(uint8_t tone, uint16_t& head, uint16_t& tail) {
  switch (tone % 4) {
    case 0: head = C(255, 240, 190); tail = C(255, 150, 30); break;
    case 1: head = C(255, 210, 120); tail = C(230, 80, 20); break;
    case 2: head = C(255, 170, 90);  tail = C(190, 30, 20); break;
    default: head = C(255, 250, 230); tail = C(255, 190, 60); break;
  }
}

static void drawSparksCenter(bool force) {
  char t[16], d[24]; int mk;
  getClockStrings(t, sizeof(t), d, sizeof(d), mk);
  if (!force && mk == s_lastMinute3) return;
  s_lastMinute3 = mk;
  // dark plate behind the text for readability
  s_scr->fillRoundRect(50, 92, 380, 150, 14, C(6, 5, 6));
  s_scr->drawRoundRect(50, 92, 380, 150, 14, C(70, 24, 18));
  neonTextCentered("HOTHEAD 3.5", 106, 28, 32, kNeonRed, 1.0f, -1);
  neonTextCentered(t, 152, 26, 36, kNeonIce, 1.0f, -1);
  neonTextCentered(d, 200, 15, 18, kNeonAmber, 1.0f, -1);
}

static void respawnSpark(Spark& s, bool top) {
  s.x = (float)(esp_random() % SCREEN_W);
  s.y = top ? -(float)(esp_random() % 60) : (float)(esp_random() % SCREEN_H);
  s.vy = 3.0f + (esp_random() % 50) / 10.0f;
  s.len = 6.0f + (esp_random() % 16);
  s.tone = esp_random() % 4;
}

static void enterSparks() {
  s_scr->fillScreen(C(4, 3, 4));
  for (int i = 0; i < SPK_N; i++) respawnSpark(s_spk[i], false);
  drawSparksCenter(true);
  pushAll();
}

static void tickSparks() {
  for (int i = 0; i < SPK_N; i++) {
    Spark& s = s_spk[i];
    // erase previous streak
    s_scr->drawFastVLine((int)s.x, (int)(s.y - s.len), (int)s.len + 2, C(4, 3, 4));
    s.y += s.vy;
    s.x += ((int)(esp_random() % 3) - 1) * 0.35f;
    if (s.y - s.len > SCREEN_H) respawnSpark(s, true);
    uint16_t head, tail;
    sparkColor(s.tone, head, tail);
    int x = (int)s.x, yb = (int)s.y, yt = (int)(s.y - s.len);
    s_scr->drawFastVLine(x, yt, (int)(s.len * 0.6f), tail);
    s_scr->drawFastVLine(x, yt + (int)(s.len * 0.6f), (int)(s.len * 0.4f) + 1, head);
    (void)yb;
  }
  // sparks may have crossed the center plate: repaint plate + text every frame (small area)
  drawSparksCenter(true);
  pushAll();
}

// ===========================================================================
// MODE 4 — Custom Uploaded Slideshow (/screensaver/*.rgb565, big-endian)
// File format: 480 x 320 pixels, 2 bytes per pixel, HIGH byte first (big-endian
// RGB565). Drawn with draw16bitBeRGBBitmap, which streams bytes as-is to the LCD.
// ===========================================================================
#define SS_MAX_IMAGES 40
static String*  s_imgNames = nullptr;   // allocated in PSRAM only while needed? keep simple: fixed small array of Strings
static uint8_t  s_imgCount = 0;
static uint8_t  s_imgIdx   = 0;
static uint32_t s_imgNextMs = 0;
static int      s_lastSlideKey = -999;
static bool     s_slideFallback = false;

static void scanImages() {
  s_imagesDirty = false;
  if (!s_imgNames) s_imgNames = new String[SS_MAX_IMAGES];
  s_imgCount = 0;
  if (!g_sdMounted || !s_imgNames) return;
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  File dir = SD.open(SS_DIR);
  if (dir && dir.isDirectory()) {
    File f = dir.openNextFile();
    while (f && s_imgCount < SS_MAX_IMAGES) {
      if (!f.isDirectory()) {
        String n = f.name();
        int slash = n.lastIndexOf('/');
        if (slash >= 0) n = n.substring(slash + 1);
        String ln = n; ln.toLowerCase();
        if (ln.endsWith(".rgb565") && !n.startsWith(".") && f.size() == (size_t)SCREEN_W * SCREEN_H * 2) {
          s_imgNames[s_imgCount++] = n;
        }
      }
      f.close();
      f = dir.openNextFile();
    }
  }
  if (dir) dir.close();
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
  // insertion sort alphabetically
  for (int i = 1; i < s_imgCount; i++) {
    String k = s_imgNames[i];
    int j = i - 1;
    while (j >= 0 && s_imgNames[j].compareTo(k) > 0) { s_imgNames[j + 1] = s_imgNames[j]; j--; }
    s_imgNames[j + 1] = k;
  }
  Serial.printf("[SS] Slideshow: %u image(s) in %s\n", s_imgCount, SS_DIR);
}

static bool drawSlideImage(const String& name) {
  const int rows = 16;
  size_t bytes = (size_t)SCREEN_W * rows * 2;
  uint8_t* buf = (uint8_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) buf = (uint8_t*)malloc(bytes);
  if (!buf) return false;
  String path = String(SS_DIR) + "/" + name;
  bool ok = true;
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  File f = SD.open(path.c_str(), FILE_READ);
  if (!f) ok = false;
  for (int y = 0; ok && y < SCREEN_H; y += rows) {
    int h = min(rows, SCREEN_H - y);
    size_t want = (size_t)SCREEN_W * h * 2;
    if (f.read(buf, want) != (int)want) { ok = false; break; }
    s_lcd->draw16bitBeRGBBitmap(0, y, (uint16_t*)buf, SCREEN_W, h);
  }
  if (f) f.close();
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
  free(buf);
  return ok;
}

static void drawSlidePill(bool force) {
  char t[16], d[24]; int mk;
  getClockStrings(t, sizeof(t), d, sizeof(d), mk);
  int key = mk * 16 + statusKey();
  if (!force && key == s_lastSlideKey) return;
  s_lastSlideKey = key;
  char b[24]; batteryText(b, sizeof(b));
  char line[48];
  snprintf(line, sizeof(line), "%s  %s", t, b);
  s_scr->setFont((const GFXfont*)nullptr);
  s_scr->setTextSize(2);
  int tw = (int)strlen(line) * 12;
  s_scr->setTextSize(1);
  int pw = tw + 26, ph = 26;
  int px = SCREEN_W - pw - 10, py = SCREEN_H - ph - 10;
  s_scr->fillRoundRect(px, py, pw, ph, 8, C(10, 10, 12));
  s_scr->drawRoundRect(px, py, pw, ph, 8, C(120, 30, 30));
  s_scr->setTextSize(2);
  s_scr->setTextColor(C(235, 240, 245));
  s_scr->setCursor(px + 9, py + 5);
  s_scr->print(line);
  s_scr->setTextSize(1);
  s_scr->fillCircle(px + pw - 10, py + ph / 2, 3, s_st.wifi ? C(60, 220, 120) : C(110, 60, 60));
  push(px, py, pw, ph);
}

static void showSlide(uint32_t now) {
  if (s_imgCount == 0) return;
  if (s_imgIdx >= s_imgCount) s_imgIdx = 0;
  drawSlideImage(s_imgNames[s_imgIdx]);
  drawSlidePill(true);
  s_imgNextMs = now + 15000;
}

static void enterSlideshow(uint32_t now) {
  if (s_imagesDirty) scanImages();
  if (s_imgCount == 0) {
    s_slideFallback = true;
    s_mode = 0;
    Serial.println("[SS] No slideshow images -> falling back to Hothead 3.5 Neon Sign");
    enterNeon(now);
    return;
  }
  s_slideFallback = false;
  s_imgIdx = 0;
  showSlide(now);
}

static void tickSlideshow(uint32_t now) {
  if (s_imagesDirty) {
    scanImages();
    if (s_imgCount == 0) { s_mode = 0; enterNeon(now); return; }
    s_imgIdx = 0;
    showSlide(now);
    return;
  }
  if (s_imgCount > 1 && (int32_t)(now - s_imgNextMs) >= 0) {
    s_imgIdx = (s_imgIdx + 1) % s_imgCount;
    showSlide(now);
    return;
  }
  drawSlidePill(false);
}

// ===========================================================================
// Public API
// ===========================================================================
static void enterMode(uint32_t now) {
  switch (s_mode) {
    case 1: drawStealthAll(); break;
    case 2: enterBounce(); break;
    case 3: enterSparks(); break;
    case 4: enterSlideshow(now); break;
    case 0:
    default: s_mode = 0; enterNeon(now); break;
  }
}

void screensaverInit(Arduino_GFX* display, Arduino_Canvas* scratchCanvas) {
  s_lcd = display;
  s_scr = scratchCanvas;
}

bool screensaverIsActive() { return s_active; }

void screensaverEnter(int mode, const ScreensaverStatus& st) {
  if (!s_lcd || !s_scr || !s_scr->getFramebuffer()) return;
  s_st = st;
  if (mode < 0) mode = g_cfg.ssMode;
  if (mode >= SS_MODE_COUNT) mode = 0;
  s_mode = (uint8_t)mode;
  s_active = true;
  uint32_t now = millis();
  s_lastFrameMs = now;
  Serial.printf("[SS] Screensaver ON (mode %u)\n", s_mode);
  enterMode(now);
}

void screensaverExit() {
  if (!s_active) return;
  s_active = false;
  Serial.println("[SS] Screensaver OFF");
}

void screensaverTick(uint32_t now, const ScreensaverStatus& st) {
  if (!s_active) return;
  uint32_t interval = (s_mode == 0 || s_mode == 1) ? 80 : 66;
  if (now - s_lastFrameMs < interval) return;
  s_lastFrameMs = now;
  s_st = st;
  switch (s_mode) {
    case 1: tickStealth(); break;
    case 2: tickBounce(now); break;
    case 3: tickSparks(); break;
    case 4: tickSlideshow(now); break;
    default: tickNeon(now); break;
  }
}

void screensaverQueueTest(int mode) {
  s_testMode = mode;
  s_testQueued = true;
}

bool screensaverConsumeTest(int& mode) {
  if (!s_testQueued) return false;
  s_testQueued = false;
  mode = s_testMode;
  return true;
}

void screensaverNotifyImagesChanged() { s_imagesDirty = true; }
