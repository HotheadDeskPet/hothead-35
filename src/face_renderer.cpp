static void buildCapMasks();
#include "face_renderer.h"
#include "roster_pack.h"
#include "board_pins.h"
#include "config_store.h"
#include "audio_engine.h"
#include "clip_bank.h"
#include "web_portal.h"
#include <LittleFS.h>
#include <math.h>

static Arduino_GFX*    s_disp   = nullptr;
static Arduino_Canvas* s_canvas = nullptr;

// Hothead base sprite (RGB565, 0x0000 = transparent)
static uint16_t* s_spriteBuf = nullptr;
static uint16_t  s_spriteW   = 0;
static uint16_t  s_spriteH   = 0;

// Smooth animation internal state
static float s_curLookX = 0.0f;
static float s_curLookY = 0.0f;
static uint32_t s_nextBlinkMs = 3000;
static uint32_t s_blinkEndMs  = 0;

struct SteamPuff {
  float x, y, vx, vy, r, life, maxLife;
  bool active;
};
static SteamPuff s_puffs[14];

// v1.3 cap-flip masks (1 = pixel belongs to terminal+red snapback / inside head silhouette)
static uint8_t* s_capMask = nullptr;
static uint8_t* s_headMask = nullptr;
static int s_capMaskRows = 0;

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

static uint16_t lerpColor(uint8_t r1, uint8_t g1, uint8_t b1,
                          uint8_t r2, uint8_t g2, uint8_t b2, float t) {
  if (t < 0.0f) t = 0.0f;
  if (t > 1.0f) t = 1.0f;
  return rgb565(
    (uint8_t)(r1 + (r2 - r1) * t),
    (uint8_t)(g1 + (g2 - g1) * t),
    (uint8_t)(b1 + (b2 - b1) * t)
  );
}

static void getRageRGB(float rage, uint8_t& r, uint8_t& g, uint8_t& b) {
  if (rage < 35.0f) {
    float t = rage / 35.0f;
    r = 255;
    g = (uint8_t)(165 - 75 * t);
    b = (uint8_t)(30 - 10 * t);
  } else if (rage < 75.0f) {
    float t = (rage - 35.0f) / 40.0f;
    r = 255;
    g = (uint8_t)(90 - 68 * t);
    b = (uint8_t)(20 - 10 * t);
  } else {
    float t = (rage - 75.0f) / 25.0f;
    r = 255;
    g = (uint8_t)(22 - 22 * t);
    b = (uint8_t)(10 + 30 * t);
  }
}

static void loadHotheadSprite() {
  if (!g_littleFsMounted) return;
  File f = LittleFS.open("/ui/hothead_base.rgb565", FILE_READ);
  if (!f) {
    Serial.println("[FACE] WARN: /ui/hothead_base.rgb565 not found, using fallback face");
    return;
  }
  uint16_t hdr[2] = { 0, 0 };
  if (f.read((uint8_t*)hdr, 4) != 4 || hdr[0] == 0 || hdr[1] == 0 || hdr[0] > SCREEN_W || hdr[1] > SCREEN_H) {
    Serial.println("[FACE] WARN: invalid sprite header");
    f.close();
    return;
  }
  size_t bytes = (size_t)hdr[0] * (size_t)hdr[1] * sizeof(uint16_t);
  uint16_t* buf = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  if (!buf) {
    Serial.printf("[FACE] WARN: sprite PSRAM alloc (%u B) failed\n", (unsigned)bytes);
    f.close();
    return;
  }
  size_t got = f.read((uint8_t*)buf, bytes);
  f.close();
  if (got != bytes) {
    Serial.printf("[FACE] WARN: short sprite read (%u / %u)\n", (unsigned)got, (unsigned)bytes);
    free(buf);
    return;
  }
  s_spriteBuf = buf;
  s_spriteW   = hdr[0];
  s_spriteH   = hdr[1];
  Serial.printf("[FACE] Loaded Hothead mascot sprite %ux%u (%u bytes in PSRAM)\n",
                s_spriteW, s_spriteH, (unsigned)bytes);
}

Arduino_Canvas* faceGetCanvas() { return s_canvas; }

bool faceInit(Arduino_GFX* display) {
  s_disp = display;
  s_canvas = new Arduino_Canvas(SCREEN_W, SCREEN_H, s_disp);
  if (!s_canvas || !s_canvas->begin(GFX_SKIP_OUTPUT_BEGIN)) {
    Serial.println("[FACE] Canvas PSRAM alloc failed!");
    return false;
  }
  for (int i = 0; i < 14; i++) s_puffs[i].active = false;
  loadHotheadSprite();
  buildCapMasks();
  return true;
}

static void blitSpriteKeyed(Arduino_Canvas* canvas, int dstX, int dstY, int clipTop, int clipBottom) {
  if (!s_spriteBuf || !canvas) return;
  uint16_t* fb = canvas->getFramebuffer();
  if (!fb) return;

  int yStart = max(0, clipTop - dstY);
  int yEnd   = min((int)s_spriteH, clipBottom - dstY);
  int xStart = max(0, -dstX);
  int xEnd   = min((int)s_spriteW, SCREEN_W - dstX);

  for (int sy = yStart; sy < yEnd; sy++) {
    const uint16_t* srcRow = s_spriteBuf + (size_t)sy * s_spriteW;
    uint16_t* dstRow = fb + (size_t)(dstY + sy) * SCREEN_W + dstX;
    for (int sx = xStart; sx < xEnd; sx++) {
      uint16_t px = srcRow[sx];
      if (px != 0x0000) {
        dstRow[sx] = px;
      }
    }
  }
}


static void drawThickBar(Arduino_GFX* g, int x0, int y0, int x1, int y1, int thickness, uint16_t color);
static void drawSparkBolt(Arduino_GFX* g, int x0, int y0, int x1, int y1, int segs, int jitter, uint16_t outerCol);
static void drawPrankFxCenter(Arduino_Canvas* g, const FaceState& st, uint32_t now);

// ---------------------------------------------------------------------------
// v1.3 PRANK / TORMENT MODE
// ---------------------------------------------------------------------------
static const int kCapRowEnd = 100;  // sprite rows [0, kCapRowEnd) hold the terminal + red snapback

uint32_t facePrankDurationMs(PrankType p) {
  switch (p) {
    case PRANK_WATER:  return 3500;
    case PRANK_HORN:   return 2400;
    case PRANK_WRENCH: return 2800;
    case PRANK_SPLAT:  return 4000;
    case PRANK_CAP:    return 2000;
    default:           return 0;
  }
}

static inline bool prankActive(const FaceState& st, uint32_t now) {
  return st.prank != PRANK_NONE && now < st.prankUntilMs && now >= st.prankStartMs;
}

static inline float prankElapsed(const FaceState& st, uint32_t now) {
  return (now - st.prankStartMs) * 0.001f;
}

// Deterministic pseudo-random 0..1 from an integer seed (stable per droplet)
static inline float hash01(uint32_t n) {
  n ^= n >> 16; n *= 0x7feb352dU; n ^= n >> 15; n *= 0x846ca68bU; n ^= n >> 16;
  return (n & 0xFFFF) / 65535.0f;
}

static inline bool isCapRedPx(uint16_t p) {
  int r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
  return r >= 12 && r * 2 > (g * 3) / 2 + 4 && r > b + 5;
}
static inline bool isDarkPx(uint16_t p) {
  int r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
  return r < 8 && g < 16 && b < 8;
}

// Build masks: terminal+cap pixels that fly off during Cap Flip, and head pixels underneath.
static void buildCapMasks() {
  if (!s_spriteBuf || s_capMask) return;
  int rows = min((int)s_spriteH, kCapRowEnd);
  size_t n = (size_t)s_spriteW * rows;
  s_capMask  = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  s_headMask = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  if (!s_capMask || !s_headMask) {
    Serial.println("[FACE] WARN: cap mask alloc failed");
    if (s_capMask) free(s_capMask);
    if (s_headMask) free(s_headMask);
    s_capMask = s_headMask = nullptr;
    return;
  }
  memset(s_capMask, 0, n);
  memset(s_headMask, 0, n);
  // Pass 1: terminal (everything above the cap) + red cap pixels
  for (int y = 0; y < rows; y++) {
    for (int x = 0; x < s_spriteW; x++) {
      uint16_t p = s_spriteBuf[(size_t)y * s_spriteW + x];
      if (p == 0x0000) continue;
      if (y < 37 || isCapRedPx(p)) s_capMask[y * s_spriteW + x] = 1;
      // head (ceramic) silhouette: leftmost/rightmost opaque non-brim pixels
    }
  }
  // Pass 2: dark outlines within 2 px of a cap pixel (rows >= 34) belong to the cap
  for (int y = 34; y < rows; y++) {
    for (int x = 0; x < s_spriteW; x++) {
      size_t i = (size_t)y * s_spriteW + x;
      if (s_capMask[i]) continue;
      uint16_t p = s_spriteBuf[i];
      if (p == 0x0000 || !isDarkPx(p)) continue;
      bool near = false;
      for (int dy = -2; dy <= 2 && !near; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
          int yy = y + dy, xx = x + dx;
          if (yy < 0 || yy >= rows || xx < 0 || xx >= s_spriteW) continue;
          if (s_capMask[yy * s_spriteW + xx] && isCapRedPx(s_spriteBuf[(size_t)yy * s_spriteW + xx])) { near = true; break; }
        }
      }
      if (near) s_capMask[i] = 1;
    }
  }
  // Head mask: inside the ceramic cylinder for each row (between its outer dark edges, excluding brim)
  for (int y = 37; y < rows; y++) {
    int left = -1, right = -1;
    for (int x = 0; x < s_spriteW; x++) {
      uint16_t p = s_spriteBuf[(size_t)y * s_spriteW + x];
      if (p == 0x0000) continue;
      if (x > 112) break;               // brim lives to the right of the cylinder
      if (left < 0) left = x;
      right = x;
    }
    if (left < 0) continue;
    for (int x = left; x <= right; x++) s_headMask[y * s_spriteW + x] = 1;
  }
  s_capMaskRows = rows;
  Serial.printf("[FACE] Cap-flip masks built (%d rows)\n", rows);
}

static inline uint16_t blend565(uint16_t dst, uint16_t src, uint8_t a) {
  // a: 0..32
  uint32_t ia = 32 - a;
  uint32_t rb = (((dst & 0xF81F) * ia + (src & 0xF81F) * a) >> 5) & 0xF81F;
  uint32_t g  = (((dst & 0x07E0) * ia + (src & 0x07E0) * a) >> 5) & 0x07E0;
  return (uint16_t)(rb | g);
}

static void blendPixel(uint16_t* fb, int x, int y, uint16_t col, uint8_t a) {
  if (!fb || x < 0 || x >= SCREEN_W || y < 39 || y >= 258) return;
  uint16_t* p = fb + (size_t)y * SCREEN_W + x;
  *p = blend565(*p, col, a);
}

static void blendCircle(uint16_t* fb, int cx, int cy, int r, uint16_t col, uint8_t a) {
  if (!fb || r <= 0) return;
  for (int dy = -r; dy <= r; dy++) {
    int span = (int)sqrtf((float)(r * r - dy * dy));
    for (int dx = -span; dx <= span; dx++) blendPixel(fb, cx + dx, cy + dy, col, a);
  }
}

static void blendEllipse(uint16_t* fb, int cx, int cy, int rx, int ry, uint16_t col, uint8_t a) {
  if (!fb || rx <= 0 || ry <= 0) return;
  for (int dy = -ry; dy <= ry; dy++) {
    float f = 1.0f - (float)(dy * dy) / (float)(ry * ry);
    int span = (int)(rx * sqrtf(max(0.0f, f)));
    for (int dx = -span; dx <= span; dx++) blendPixel(fb, cx + dx, cy + dy, col, a);
  }
}

// Normal keyed blit of sprite rows [rowA, rowB) with optional per-pixel skip mask
static void blitSpriteRows(Arduino_Canvas* canvas, int dstX, int dstY, int rowA, int rowB,
                           const uint8_t* skipMask, int clipTop, int clipBottom) {
  if (!s_spriteBuf || !canvas) return;
  uint16_t* fb = canvas->getFramebuffer();
  if (!fb) return;
  int yStart = max(max(0, rowA), clipTop - dstY);
  int yEnd   = min(min((int)s_spriteH, rowB), clipBottom - dstY);
  int xStart = max(0, -dstX);
  int xEnd   = min((int)s_spriteW, SCREEN_W - dstX);
  for (int sy = yStart; sy < yEnd; sy++) {
    const uint16_t* srcRow = s_spriteBuf + (size_t)sy * s_spriteW;
    uint16_t* dstRow = fb + (size_t)(dstY + sy) * SCREEN_W + dstX;
    for (int sx = xStart; sx < xEnd; sx++) {
      uint16_t px = srcRow[sx];
      if (px == 0x0000) continue;
      if (skipMask && sy < s_capMaskRows && skipMask[sy * s_spriteW + sx]) continue;
      dstRow[sx] = px;
    }
  }
}

// Cap Flip: draw body without cap/terminal, fill the exposed head top with ceramic shading,
// then draw the terminal+cap lifted and tilted above the head.
static void drawCapFlipSprite(Arduino_Canvas* g, int sx, int sy, float t, int clipTop, int clipBottom) {
  uint16_t* fb = g->getFramebuffer();
  if (!fb || !s_capMask || !s_headMask) {
    blitSpriteKeyed(g, sx, sy, clipTop, clipBottom);
    return;
  }
  // Pop up quickly, hang tilted, then snap back down
  float lift, tilt;
  if (t < 0.22f) {
    float u = t / 0.22f;
    float e = 1.0f - (1.0f - u) * (1.0f - u);
    lift = 46.0f * e; tilt = -0.42f * e;
  } else if (t < 1.25f) {
    float w = sinf((t - 0.22f) * 9.0f);
    lift = 46.0f + 4.0f * w; tilt = -0.42f + 0.10f * w;
  } else if (t < 1.55f) {
    float u = (t - 1.25f) / 0.30f;
    lift = 46.0f * (1.0f - u * u); tilt = -0.42f * (1.0f - u) + 0.12f * sinf(u * 3.14159f);
  } else {
    float u = min(1.0f, (t - 1.55f) / 0.45f);
    lift = 0.0f; tilt = 0.10f * sinf(u * 3.14159f * 3.0f) * (1.0f - u);
  }

  // 1. Body rows below the cap area
  blitSpriteRows(g, sx, sy, kCapRowEnd, s_spriteH, nullptr, clipTop, clipBottom);
  // 2. Cap area rows, skipping cap/terminal pixels
  blitSpriteRows(g, sx, sy, 0, kCapRowEnd, s_capMask, clipTop, clipBottom);
  // 3. Exposed head top: ceramic fill where cap pixels were removed inside the head silhouette
  int rows = s_capMaskRows;
  for (int y = 37; y < rows; y++) {
    for (int x = 0; x < s_spriteW; x++) {
      size_t i = (size_t)y * s_spriteW + x;
      if (!s_capMask[i] || !s_headMask[i]) continue;
      int px = sx + x, py = sy + y;
      if (px < 0 || px >= SCREEN_W || py < clipTop || py >= clipBottom) continue;
      // cylindrical shading: brighter left-of-center, darker at edges
      float cxr = (x - 62) / 46.0f;
      uint16_t col;
      if (cxr < -0.55f)      col = rgb565(214, 178, 128);
      else if (cxr < -0.15f) col = rgb565(250, 226, 184);
      else if (cxr < 0.45f)  col = rgb565(240, 210, 162);
      else                   col = rgb565(206, 170, 120);
      // top rim shadow just under where the cap sat
      if (y < 42) col = blend565(col, rgb565(150, 112, 70), 10);
      fb[(size_t)py * SCREEN_W + px] = col;
    }
  }
  // top edge outline of the exposed cylinder
  for (int x = 0; x < s_spriteW; x++) {
    for (int y = 37; y < rows; y++) {
      size_t i = (size_t)y * s_spriteW + x;
      if (s_headMask[i]) {
        int px = sx + x, py = sy + y - 1;
        if (px >= 0 && px < SCREEN_W && py >= clipTop && py < clipBottom && y >= 40) {
          // only draw if this column's head top is exposed
          bool exposed = false;
          for (int yy = y; yy < min(rows, y + 6); yy++) if (s_capMask[yy * s_spriteW + x]) { exposed = true; break; }
          if (exposed) fb[(size_t)py * SCREEN_W + px] = rgb565(60, 40, 30);
        }
        break;
      }
    }
  }

  // 4. Lifted & tilted terminal + cap
  float cs = cosf(tilt), sn = sinf(tilt);
  float pcx = 66.0f, pcy = 62.0f;  // pivot: middle of the cap
  int dxLift = (int)(lift * 0.18f); // slight sideways drift
  for (int y = 0; y < rows; y++) {
    for (int x = 0; x < s_spriteW; x++) {
      size_t i = (size_t)y * s_spriteW + x;
      if (!s_capMask[i]) continue;
      uint16_t p = s_spriteBuf[i];
      float rx = x - pcx, ry = y - pcy;
      // inverse map not needed: forward-map with 2x2 supersampling via neighbours
      float fx = pcx + rx * cs - ry * sn + dxLift;
      float fy = pcy + rx * sn + ry * cs - lift;
      int bx = sx + (int)floorf(fx), by = sy + (int)floorf(fy);
      for (int oy = 0; oy <= 1; oy++) {
        for (int ox = 0; ox <= 1; ox++) {
          int X = bx + ox, Y = by + oy;
          if (X < 0 || X >= SCREEN_W || Y < clipTop || Y >= clipBottom) continue;
          fb[(size_t)Y * SCREEN_W + X] = p;
        }
      }
    }
  }

  // 5. Cartoon motion arcs beside the flying cap
  if (t < 1.55f) {
    uint16_t arc = rgb565(255, 240, 190);
    int ay = sy + 30 - (int)(lift * 0.6f);
    for (int k = 0; k < 3; k++) {
      int off = k * 7 + (int)(t * 30.0f) % 7;
      g->drawLine(sx - 4 - off, ay + 30 + k * 3, sx - 12 - off, ay + 14 + k * 3, arc);
      g->drawLine(sx + 112 + off, ay + 26 + k * 3, sx + 120 + off, ay + 10 + k * 3, arc);
    }
  }
  // impact star when it snaps back
  if (t >= 1.55f && t < 1.8f) {
    int ix = sx + 66, iy = sy + 34;
    uint16_t yel = rgb565(255, 230, 70);
    for (int k = 0; k < 8; k++) {
      float a = k * 0.7854f;
      g->drawLine(ix + (int)(cosf(a) * 10), iy + (int)(sinf(a) * 10),
                  ix + (int)(cosf(a) * 22), iy + (int)(sinf(a) * 22), yel);
    }
  }
}


static void drawStarShape(Arduino_GFX* g, int cx, int cy, float rOuter, float rot, uint16_t col, uint16_t outline) {
  int px[10], py[10];
  for (int k = 0; k < 10; k++) {
    float a = rot + k * 0.6283f - 1.5708f;
    float r = (k & 1) ? rOuter * 0.45f : rOuter;
    px[k] = cx + (int)(cosf(a) * r);
    py[k] = cy + (int)(sinf(a) * r);
  }
  for (int k = 0; k < 10; k++) {
    int n = (k + 1) % 10;
    g->fillTriangle(cx, cy, px[k], py[k], px[n], py[n], col);
  }
  if (outline != col) {
    for (int k = 0; k < 10; k++) {
      int n = (k + 1) % 10;
      g->drawLine(px[k], py[k], px[n], py[n], outline);
    }
  }
}

// ---- WATER GUN -------------------------------------------------------------
static void drawPrankWater(Arduino_Canvas* g, const FaceState& st, float t, int sx, int sy, int fx) {
  uint16_t* fb = g->getFramebuffer();
  const float streamEnd = 0.65f;
  int hitX = fx - 30, hitY = sy + 128;

  if (t < 1.8f) {
    // Water pistol on the left edge
    uint16_t blue = rgb565(30, 120, 230), dblue = rgb565(15, 60, 140), orange = rgb565(255, 150, 30);
    int gx = 6, gy = hitY + 18;
    g->fillRoundRect(gx, gy - 10, 52, 18, 5, blue);
    g->drawRoundRect(gx, gy - 10, 52, 18, 5, dblue);
    g->fillRect(gx + 50, gy - 6, 14, 8, orange);          // nozzle
    g->fillRoundRect(gx + 8, gy + 6, 14, 30, 4, blue);    // grip
    g->fillRect(gx + 24, gy + 6, 5, 12, orange);          // trigger
    g->fillRect(gx + 12, gy - 18, 26, 9, rgb565(120, 210, 255)); // tank
    g->drawRoundRect(gx + 12, gy - 18, 26, 9, 3, dblue);

    // Pressurized stream: nozzle -> face, slight arc, pulsing thickness
    float prog = min(1.0f, t / 0.12f);
    int x0 = gx + 64, y0 = gy - 2;
    int steps = 26;
    for (int i = 0; i <= steps; i++) {
      float u = (float)i / steps;
      if (u > prog) break;
      float x = x0 + (hitX - x0) * u;
      float y = y0 + (hitY - y0) * u - sinf(u * 3.14159f) * 10.0f;
      float wob = sinf(u * 22.0f - t * 60.0f) * 2.0f;
      int thick = 4 + (int)(u * 5.0f) + ((i + (int)(t * 40)) % 3);
      blendCircle(fb, (int)x, (int)(y + wob), thick + 2, rgb565(40, 150, 255), 14);
      g->fillCircle((int)x, (int)(y + wob), max(1, thick - 1), rgb565(120, 215, 255));
      if ((i & 1) == 0) g->drawPixel((int)x, (int)(y + wob) - 1, RGB565_WHITE);
    }
    // splash burst at impact
    if (t > 0.10f) {
      blendCircle(fb, hitX + 6, hitY, 9 + (int)(3 * sinf(t * 40.0f)), rgb565(170, 230, 255), 20);
      for (int k = 0; k < 9; k++) {
        float a = -2.6f + k * 0.42f + sinf(t * 30 + k) * 0.1f;
        float d = 10 + 14 * fabsf(sinf(t * 18 + k));
        int px = hitX + (int)(cosf(a) * d), py = hitY + (int)(sinf(a) * d);
        g->fillCircle(px, py, 2 + (k % 2), rgb565(150, 225, 255));
      }
    }
  }

  // 17 translucent blue droplets splashing, sliding and dripping down the face
  const int N = 17;
  for (int i = 0; i < N; i++) {
    float h1 = hash01(i * 7919 + 13), h2 = hash01(i * 104729 + 7), h3 = hash01(i * 31337 + 3);
    float delay = 0.10f + h3 * 0.25f;
    if (t < delay) continue;
    float age = t - delay;
    int r = 3 + (int)(h2 * 3.0f);
    float x, y;
    if (age < 0.28f) {
      // splash outward from impact
      float a = -3.0f + h1 * 3.4f;
      float d = 6 + age * (40 + h2 * 50);
      x = hitX + 18 + cosf(a) * d;
      y = hitY + sinf(a) * d * 0.7f + age * age * 120.0f;
    } else {
      // landed: slide down the ceramic, accelerating, with slight sideways drift
      float land = age - 0.28f;
      x = fx - 38 + h1 * 76 + sinf(land * 3.0f + i) * 2.0f;
      float y0 = sy + 92 + h2 * 50;
      // slow slide with occasional stick-slip pauses, stays on the face for the full prank
      float slideT = land - 0.25f * (0.5f + 0.5f * sinf(land * 5.0f + i));
      y = y0 + slideT * (8.0f + h3 * 7.0f) + slideT * slideT * 1.5f;
      if (y > 214.0f) y = 214.0f + fmodf(y - 214.0f, 6.0f);  // stay above the banner
    }
    if (y > 254) continue;
    // teardrop: round body + short tail above while sliding
    blendCircle(fb, (int)x, (int)y, r + 1, rgb565(20, 90, 210), 12);
    blendCircle(fb, (int)x, (int)y, r, rgb565(70, 170, 255), 22);
    if (age >= 0.28f) {
      int tail = 4 + (int)(h2 * 8);
      for (int k = 1; k <= tail; k++) blendPixel(fb, (int)x, (int)y - r - k, rgb565(90, 185, 255), 16);
    }
    g->drawPixel((int)x - r / 2, (int)y - r / 2, RGB565_WHITE);
  }

  // Wet sheen streaks on the ceramic
  for (int k = 0; k < 5; k++) {
    int x = fx - 34 + k * 17;
    int y0 = sy + 100 + (k % 3) * 9;
    int len = (int)min(70.0f, t * 26.0f);
    for (int y = y0; y < y0 + len && y < 250; y++) blendPixel(fb, x, y, rgb565(120, 200, 255), 9);
  }

  // Short-circuit blue/white electric sparks crackling off the top terminal
  int tx = sx + 67, ty = sy + 6;
  uint16_t cA = ((int)(t * 25) & 1) ? rgb565(80, 200, 255) : rgb565(180, 235, 255);
  uint16_t cB = rgb565(140, 120, 255);
  drawSparkBolt(g, tx - 5, ty + 2, tx - 50 - random(0, 30), ty + random(-14, 18), 4, 8, cA);
  drawSparkBolt(g, tx + 5, ty + 2, tx + 50 + random(0, 30), ty + random(-14, 18), 4, 8, cA);
  drawSparkBolt(g, tx, ty - 2, tx + random(-30, 31), max(40, (int)(ty - 8 - random(0, 14))), 3, 6, RGB565_WHITE);
  if (random(100) < 70) drawSparkBolt(g, tx - 8, ty + 12, tx - 60 - random(0, 25), ty + 30 + random(-6, 16), 4, 9, cB);
  if (random(100) < 70) drawSparkBolt(g, tx + 8, ty + 12, tx + 60 + random(0, 25), ty + 30 + random(-6, 16), 4, 9, cB);
  if (random(100) < 40) drawSparkBolt(g, fx + random(-30, 30), sy + 150, fx + random(-60, 60), sy + 190 + random(0, 20), 3, 6, cA);
  g->fillCircle(tx, ty + 2, 7, cA);
  g->fillCircle(tx, ty + 2, 4, RGB565_WHITE);
}

// ---- AIR HORN --------------------------------------------------------------
static void drawPrankHorn(Arduino_Canvas* g, float t, int sx, int sy, int fx) {
  uint16_t red = rgb565(220, 35, 30), dred = rgb565(120, 10, 10), dark = rgb565(30, 20, 20);
  int bx = 4, by = sy + 120;
  // cartoon air horn: flared bell pointing right + canister
  g->fillTriangle(bx + 44, by - 8, bx + 86, by - 30, bx + 86, by + 30, red);
  g->fillTriangle(bx + 44, by - 8, bx + 86, by + 30, bx + 44, by + 8, red);
  g->fillEllipse(bx + 86, by, 5, 30, rgb565(255, 90, 60));
  g->drawEllipse(bx + 86, by, 5, 30, dred);
  g->fillRoundRect(bx + 8, by - 9, 38, 18, 4, rgb565(200, 30, 28));
  g->drawRoundRect(bx + 8, by - 9, 38, 18, 4, dred);
  g->fillRect(bx, by - 5, 9, 10, dark);
  g->fillRoundRect(bx + 16, by - 22, 12, 14, 3, rgb565(60, 60, 70)); // pump button
  g->setTextSize(1);
  g->setTextColor(RGB565_WHITE);
  g->setCursor(bx + 14, by - 4);
  g->print("HORN");

  // Expanding yellow/orange concentric sound-wave arcs
  int ox = bx + 90, oy = by;
  for (int k = 0; k < 5; k++) {
    float ph = fmodf(t * 2.2f + k * 0.2f, 1.0f);
    int rr = 62 + (int)(ph * 110.0f) + k * 3;
    uint16_t col = (k & 1) ? rgb565(255, 210, 40) : rgb565(255, 140, 20);
    for (int w = 0; w < 3; w++) {
      g->drawArc(ox, oy, rr + w, rr + w, 300.0f, 360.0f, col);
      g->drawArc(ox, oy, rr + w, rr + w, 0.0f, 60.0f, col);
    }
  }
  // small arcs on the right side too (sound everywhere)
  for (int k = 0; k < 3; k++) {
    float ph = fmodf(t * 2.0f + k * 0.33f, 1.0f);
    int rr = 20 + (int)(ph * 90.0f);
    g->drawArc(sx + 130, sy + 130, rr, rr + 2, 300.0f, 360.0f, rgb565(255, 190, 40));
    g->drawArc(sx + 130, sy + 130, rr, rr + 2, 0.0f, 60.0f, rgb565(255, 190, 40));
  }
}

// ---- WRENCH BONK -----------------------------------------------------------
static void drawWrenchShape(Arduino_GFX* g, float hx, float hy, float ang, float len) {
  // open-end wrench: handle from head (hx,hy) going back along -ang, open jaw at head
  float ca = cosf(ang), sa = sinf(ang);
  float ex = hx - ca * len, ey = hy - sa * len;
  uint16_t steel = rgb565(196, 202, 212), dark = rgb565(70, 76, 88), light = rgb565(240, 244, 250);
  drawThickBar(g, (int)hx, (int)hy, (int)ex, (int)ey, 13, dark);
  drawThickBar(g, (int)hx, (int)hy, (int)ex, (int)ey, 9, steel);
  g->drawLine((int)(hx - sa * 2), (int)(hy + ca * 2), (int)(ex - sa * 2), (int)(ey + ca * 2), light);
  // ring at the far end
  g->fillCircle((int)ex, (int)ey, 11, dark);
  g->fillCircle((int)ex, (int)ey, 9, steel);
  g->fillCircle((int)ex, (int)ey, 4, rgb565(20, 16, 20));
  // open jaw head
  g->fillCircle((int)hx, (int)hy, 15, dark);
  g->fillCircle((int)hx, (int)hy, 12, steel);
  // jaw opening toward the strike direction (along ang)
  float jx = hx + ca * 8, jy = hy + sa * 8;
  drawThickBar(g, (int)hx, (int)hy, (int)(jx + ca * 8), (int)(jy + sa * 8), 9, rgb565(20, 16, 20));
}

static void drawPrankWrench(Arduino_Canvas* g, float t, int sx, int sy) {
  int tx = sx + 67, ty = sy + 8;
  const float swing = 0.55f;
  if (t < swing + 0.35f) {
    float ang, hx, hy;
    if (t < swing) {
      float u = t / swing;
      u = u * u; // accelerate into the hit
      ang = -2.3f + (1.25f) * u;          // from raised up-left to down onto terminal
      float d = 34.0f;
      hx = tx + 10 - cosf(ang) * d * (1 - u) * 0.0f;
      hy = ty - 6;
      // head approaches the terminal
      hx = tx + (1.0f - u) * 40.0f;
      hy = ty - (1.0f - u) * 10.0f;
    } else {
      float u = (t - swing) / 0.35f;
      ang = 1.25f - 1.9f * u;             // bounce back up and away
      hx = tx + u * 70.0f;
      hy = ty - 6 - u * 50.0f;
    }
    drawWrenchShape(g, hx, hy, ang, 78.0f);
  }
  // BONK starburst
  if (t >= swing && t < swing + 0.55f) {
    float u = (t - swing) / 0.55f;
    float r = 18 + u * 22;
    drawStarShape(g, tx + 6, ty - 2, r, t * 3.0f, rgb565(255, 225, 50), rgb565(200, 90, 10));
    g->setTextSize(2);
    g->setTextColor(rgb565(40, 20, 10));
    g->setCursor(tx - 25, ty - 9);
    g->print("BONK!");
    g->setTextColor(rgb565(255, 250, 220));
    g->setCursor(tx - 26, ty - 10);
    g->print("BONK!");
  }
  // 3 golden stars orbiting above the red cap
  if (t >= swing) {
    float u = min(1.0f, (t - swing) / 0.25f);
    int cx = sx + 66, cy = sy + 8;
    for (int k = 0; k < 3; k++) {
      float a = t * 5.0f + k * 2.0944f;
      int px = cx + (int)(cosf(a) * 58 * u);
      int py = cy + 2 + (int)(sinf(a) * 10 * u);
      float sc = 0.8f + 0.2f * sinf(a);
      drawStarShape(g, px, py, 15 * u * sc, t * 2.0f + k, rgb565(255, 210, 40), rgb565(170, 110, 10));
    }
  }
}

// ---- SPLAT -----------------------------------------------------------------
static void drawSplatBlob(uint16_t* fb, int cx, int cy, float scale, float slide, bool grease, uint32_t seed) {
  uint16_t main  = grease ? rgb565(28, 26, 24)   : rgb565(215, 28, 30);
  uint16_t shade = grease ? rgb565(70, 52, 20)   : rgb565(140, 12, 18);
  uint16_t hi    = grease ? rgb565(150, 110, 40) : rgb565(255, 110, 90);
  int R = (int)(34 * scale);
  // lumpy main blob
  blendEllipse(fb, cx, cy, (int)(R * 1.25f), R, shade, 30);
  blendEllipse(fb, cx, cy - 2, (int)(R * 1.15f), (int)(R * 0.9f), main, 31);
  for (int k = 0; k < 9; k++) {
    float a = k * 0.698f + hash01(seed + k) * 0.4f;
    float d = R * (0.95f + hash01(seed + k * 7) * 0.45f);
    int lx = cx + (int)(cosf(a) * d * 1.2f);
    int ly = cy + (int)(sinf(a) * d);
    int lr = (int)(R * (0.25f + hash01(seed + k * 13) * 0.3f));
    blendCircle(fb, lx, ly, lr, main, 31);
  }
  // drips running down, growing with slide
  for (int k = 0; k < 4; k++) {
    float h = hash01(seed + 100 + k);
    int dx = cx - (int)(R * 0.9f) + (int)(k * R * 0.6f);
    int len = (int)(slide * (30 + h * 60));
    int w = 3 + (int)(h * 3);
    for (int y = 0; y < len; y++) {
      int ww = (y > len - 6) ? w + 1 : w;
      for (int x = -ww; x <= ww; x++) blendPixel(fb, dx + x, cy + R / 2 + y, (x == -ww) ? shade : main, 31);
    }
    if (len > 4) blendCircle(fb, dx, cy + R / 2 + len, w + 2, main, 31);
  }
  // highlight
  blendEllipse(fb, cx - R / 3, cy - R / 3, R / 3, R / 5, hi, 20);
  if (!grease) {
    // tiny yellow tomato seeds
    for (int k = 0; k < 7; k++) {
      float a = hash01(seed + 200 + k) * 6.283f;
      float d = hash01(seed + 300 + k) * R * 0.8f;
      int px = cx + (int)(cosf(a) * d * 1.1f), py = cy + (int)(sinf(a) * d);
      blendEllipse(fb, px, py, 2, 3, rgb565(255, 225, 90), 31);
    }
  } else {
    // amber streaks in the grease
    for (int k = 0; k < 4; k++) {
      int px = cx - R / 2 + k * R / 3, py = cy + (int)(hash01(seed + 400 + k) * R) - R / 2;
      blendEllipse(fb, px, py, 5, 2, rgb565(120, 84, 28), 18);
    }
  }
}

static void drawPrankSplat(Arduino_Canvas* g, const FaceState& st, float t, int fx, int sy) {
  uint16_t* fb = g->getFramebuffer();
  bool grease = (st.prankVariant & 1) != 0;
  float scale = (t < 0.12f) ? (0.3f + 0.7f * t / 0.12f) : 1.0f + 0.08f * sinf(min(1.0f, (t - 0.12f) / 0.2f) * 3.14159f);
  float slide = constrain((t - 0.3f) / 3.4f, 0.0f, 1.0f);
  int cx = fx + 2;
  int cy = sy + 136 + (int)(slide * 34.0f);
  // fade out in the last 0.4 s
  drawSplatBlob(fb, cx, cy, scale, slide, grease, 17 + st.prankVariant * 31);
  if (t < 0.25f) {
    // impact flecks
    uint16_t col = grease ? rgb565(40, 36, 30) : rgb565(220, 40, 35);
    for (int k = 0; k < 10; k++) {
      float a = k * 0.628f;
      float d = 40 + t * 160;
      g->fillCircle(cx + (int)(cosf(a) * d * 1.2f), cy + (int)(sinf(a) * d), 3, col);
    }
  }
}

static void drawThickBar(Arduino_GFX* g, int x0, int y0, int x1, int y1, int thickness, uint16_t color) {
  float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
  float len = sqrtf(dx * dx + dy * dy);
  if (len < 1.0f) return;
  float nx = -dy / len * (thickness * 0.5f);
  float ny =  dx / len * (thickness * 0.5f);
  int ax = (int)(x0 + nx), ay = (int)(y0 + ny);
  int bx = (int)(x0 - nx), by = (int)(y0 - ny);
  int cx = (int)(x1 + nx), cy = (int)(y1 + ny);
  int dxp = (int)(x1 - nx), dyp = (int)(y1 - ny);
  g->fillTriangle(ax, ay, bx, by, cx, cy, color);
  g->fillTriangle(bx, by, cx, cy, dxp, dyp, color);
  g->fillCircle(x0, y0, thickness / 2, color);
  g->fillCircle(x1, y1, thickness / 2, color);
}

static void drawSparkBolt(Arduino_GFX* g, int x0, int y0, int x1, int y1, int segs, int jitter, uint16_t outerCol) {
  int px = x0, py = y0;
  for (int i = 1; i <= segs; i++) {
    float t = (float)i / (float)segs;
    int nx = x0 + (int)((x1 - x0) * t);
    int ny = y0 + (int)((y1 - y0) * t);
    if (i < segs) {
      nx += random(-jitter, jitter + 1);
      ny += random(-jitter, jitter + 1);
    }
    if (ny < 40) ny = 40;
    if (ny > 255) ny = 255;
    drawThickBar(g, px, py, nx, ny, 4, outerCol);
    g->drawLine(px, py, nx, ny, RGB565_WHITE);
    px = nx; py = ny;
  }
}

static void drawTerminalSparks(Arduino_GFX* g, float rage, int tx, int ty) {
  if (rage <= 60.0f) return;
  bool nuclear = (rage >= 85.0f);
  uint16_t colA = nuclear ? rgb565(255, 110, 25) : rgb565(65, 195, 255);
  uint16_t colB = nuclear ? rgb565(255, 45, 35)  : rgb565(120, 225, 255);

  // Left & right main electric arcs from spark plug terminal tip
  drawSparkBolt(g, tx - 5, ty + 2, tx - 56 - random(0, 26), ty + random(-8, 16), 3, 7, colA);
  drawSparkBolt(g, tx + 5, ty + 2, tx + 56 + random(0, 26), ty + random(-8, 16), 3, 7, colA);
  if (nuclear || random(100) < 65) {
    drawSparkBolt(g, tx - 2, ty, tx - 24 + random(-14, 15), max(41, ty - 10), 2, 5, colB);
    drawSparkBolt(g, tx + 2, ty, tx + 24 + random(-14, 15), max(41, ty - 10), 2, 5, colB);
  }
  if (nuclear) {
    drawSparkBolt(g, tx - 10, ty + 14, tx - 72 - random(0, 20), ty + 26 + random(-8, 14), 3, 8, colB);
    drawSparkBolt(g, tx + 10, ty + 14, tx + 72 + random(0, 20), ty + 26 + random(-8, 14), 3, 8, colB);
  }
  // Glowing hot core at terminal tip
  g->fillCircle(tx, ty + 2, nuclear ? 7 : 5, colA);
  g->fillCircle(tx, ty + 2, nuclear ? 4 : 3, RGB565_WHITE);
}

static void updateAndDrawSteam(Arduino_GFX* g, float rage, int sx, int sy) {
  if (rage < 38.0f) {
    for (int i = 0; i < 14; i++) s_puffs[i].active = false;
    return;
  }
  int spawnChance = (int)((rage - 35.0f) * 0.55f);
  if (random(100) < spawnChance) {
    for (int i = 0; i < 14; i++) {
      if (!s_puffs[i].active) {
        int side = random(2); // 0=left under cap, 1=right under cap brim
        if (side == 0) {
          s_puffs[i].x = sx + 14; s_puffs[i].y = sy + 74 + random(-10, 10);
          s_puffs[i].vx = -1.7f - random(10) * 0.14f; s_puffs[i].vy = -1.3f - random(10) * 0.12f;
        } else {
          s_puffs[i].x = sx + 124; s_puffs[i].y = sy + 78 + random(-10, 10);
          s_puffs[i].vx =  1.7f + random(10) * 0.14f; s_puffs[i].vy = -1.3f - random(10) * 0.12f;
        }
        s_puffs[i].r = 6.0f + random(5);
        s_puffs[i].life = 0.0f;
        s_puffs[i].maxLife = 18.0f + random(14);
        s_puffs[i].active = true;
        break;
      }
    }
  }
  bool fiery = (rage >= 80.0f);
  for (int i = 0; i < 14; i++) {
    if (!s_puffs[i].active) continue;
    s_puffs[i].x += s_puffs[i].vx;
    s_puffs[i].y += s_puffs[i].vy;
    s_puffs[i].vy -= 0.04f;
    s_puffs[i].r += 0.42f;
    s_puffs[i].life += 1.0f;
    if (s_puffs[i].life >= s_puffs[i].maxLife) {
      s_puffs[i].active = false;
      continue;
    }
    float fade = 1.0f - (s_puffs[i].life / s_puffs[i].maxLife);
    uint16_t col = fiery
      ? lerpColor(90, 20, 10, 255, 200, 60, fade)
      : lerpColor(38, 32, 36, 225, 220, 225, fade);
    g->fillCircle((int)s_puffs[i].x, (int)s_puffs[i].y, (int)s_puffs[i].r, col);
  }
}

static void drawTopHud(Arduino_GFX* g, const FaceState& st) {
  uint32_t now = millis();
  g->fillRect(0, 0, SCREEN_W, 38, rgb565(22, 16, 20));
  g->drawFastHLine(0, 38, SCREEN_W, rgb565(75, 30, 32));

  g->setTextSize(2);
  g->setTextColor(rgb565(255, 130, 90));
  g->setCursor(6, 11);
  g->print("RAGE");

  // Rage meter bar (compact to fit mode pills cleanly)
  int bx = 56, by = 9, bw = 80, bh = 20;
  g->fillRoundRect(bx, by, bw, bh, 6, rgb565(40, 28, 32));
  int fillW = (int)((bw - 4) * constrain(st.rage / 100.0f, 0.0f, 1.0f));
  uint8_t rr, gg, bb;
  getRageRGB(st.rage, rr, gg, bb);
  if (fillW > 2) {
    g->fillRoundRect(bx + 2, by + 2, fillW, bh - 4, 4, rgb565(rr, gg, bb));
  }
  g->drawRoundRect(bx, by, bw, bh, 6, rgb565(130, 95, 95));

  g->setTextSize(1);
  // v1.6.5 Clean top bar: big ROSTER + FIGHT pills, MIC / WIFI / BAT status
  uint16_t swBg = st.chillReady ? rgb565(28, 108, 62) : rgb565(46, 54, 50);
  uint16_t swBd = st.chillReady ? rgb565(110, 235, 150) : rgb565(110, 120, 115);
  g->fillRoundRect(140, 5, 78, 28, 6, swBg);
  g->drawRoundRect(140, 5, 78, 28, 6, swBd);
  g->setTextColor(RGB565_WHITE);
  g->setTextSize(2);
  g->setCursor(140 + (78 - 6 * 12) / 2, 11);
  g->print("ROSTER");

  uint16_t fgBg = st.chillReady ? rgb565(165, 42, 22) : rgb565(60, 44, 44);
  uint16_t fgBd = st.chillReady ? rgb565(255, 205, 70) : rgb565(120, 100, 100);
  g->fillRoundRect(224, 5, 74, 28, 6, fgBg);
  g->drawRoundRect(224, 5, 74, 28, 6, fgBd);
  g->drawRoundRect(225, 6, 72, 26, 5, fgBd);
  g->setTextColor(rgb565(255, 225, 120));
  g->setCursor(224 + (74 - 5 * 12) / 2, 11);
  g->print("FIGHT");

  g->setTextSize(1);
  // Status pills on right
  uint16_t micBg = g_cfg.micTrigger ? rgb565(24, 88, 44) : rgb565(55, 45, 50);
  g->fillRoundRect(300, 8, 40, 22, 5, micBg);
  g->setTextColor(RGB565_WHITE);
  g->setCursor(309, 15);
  g->print("MIC");

  uint16_t wfBg = st.wifiConnected ? rgb565(18, 92, 128) : (st.apActive ? rgb565(140, 96, 15) : rgb565(55, 45, 50));
  g->fillRoundRect(346, 8, 48, 22, 5, wfBg);
  g->setCursor(346 + (st.apActive ? 15 : 12), 15);
  g->print(st.apActive ? "AP!" : "WIFI");

  // Battery / Charging pill
  bool lowPulse = st.lowBattWarn && ((now / 350) & 1);
  uint16_t batBg = lowPulse ? rgb565(195, 25, 35) : (st.usbPlugged ? rgb565(20, 95, 52) : rgb565(45, 38, 44));
  uint16_t batBd = st.lowBattWarn ? rgb565(255, 80, 80) : (st.usbPlugged ? rgb565(80, 245, 130) : rgb565(95, 85, 95));
  g->fillRoundRect(416, 8, 58, 22, 5, batBg);
  g->drawRoundRect(416, 8, 58, 22, 5, batBd);
  g->setTextColor(RGB565_WHITE);
  if (st.batteryPct >= 0) {
    if (st.usbPlugged || st.charging) {
      // Mini green/yellow bolt on left of percentage
      int lx = 423, ly = 12;
      g->fillTriangle(lx + 4, ly, lx, ly + 7, lx + 4, ly + 7, rgb565(255, 230, 70));
      g->fillTriangle(lx + 3, ly + 6, lx + 7, ly + 6, lx + 2, ly + 13, rgb565(255, 230, 70));
      g->setCursor(434, 15);
      g->printf("%d%%", st.batteryPct);
    } else {
      g->setCursor(428, 15);
      g->printf("%d%%", st.batteryPct);
    }
  } else {
    g->setCursor(434, 15);
    g->print("USB");
  }
}

// Bottom bar geometry: 5 buttons x=4, 92 px wide, 3 px gap (prank bar: 6 buttons, 76 px wide)
static const int kBarY = 264, kBarH = 50;
static inline int mainBtnX(int i)  { return 4 + i * 95; }
static inline int prankBtnX(int i) { return 4 + i * 79; }

static void drawBarButton(Arduino_GFX* g, int bx, int bw, const char* l1, const char* l2,
                          uint16_t bg, uint16_t border, uint8_t l1Size) {
  g->fillRoundRect(bx, kBarY, bw, kBarH, 10, bg);
  g->drawRoundRect(bx, kBarY, bw, kBarH, 10, border);
  g->drawRoundRect(bx + 1, kBarY + 1, bw - 2, kBarH - 2, 9, border);
  g->setTextColor(RGB565_WHITE);
  g->setTextSize(l1Size);
  int w1 = strlen(l1) * 6 * l1Size;
  g->setCursor(bx + (bw - w1) / 2, kBarY + ((l2 && l2[0]) ? 8 : (kBarH - 8 * l1Size) / 2));
  g->print(l1);
  if (l2 && l2[0]) {
    g->setTextSize(1);
    int w2 = strlen(l2) * 6;
    g->setCursor(bx + (bw - w2) / 2, kBarY + 31);
    g->print(l2);
  }
}

static void drawBottomBar(Arduino_GFX* g, const FaceState& st) {
  g->fillRect(0, 258, SCREEN_W, 62, rgb565(18, 14, 17));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(70, 35, 38));

  if (st.prankBarOpen) {
    struct PBtn { const char* l1; const char* l2; uint16_t bg; uint16_t border; };
    PBtn pb[6] = {
      { "WATER",  "GUN",    rgb565(10, 120, 200),  rgb565(120, 220, 255) },
      { "HORN",   "AIR",    rgb565(225, 80, 20),   rgb565(255, 180, 90) },
      { "WRENCH", "BONK",   rgb565(120, 128, 140), rgb565(225, 230, 240) },
      { "SPLAT",  "MESSY",  rgb565(150, 30, 40),   rgb565(170, 160, 60) },
      { "CAP",    "FLIP",   rgb565(205, 25, 35),   rgb565(255, 120, 120) },
      { "BACK",   "",       rgb565(70, 68, 76),    rgb565(160, 158, 170) }
    };
    for (int i = 0; i < 6; i++) {
      drawBarButton(g, prankBtnX(i), 76, pb[i].l1, pb[i].l2, pb[i].bg, pb[i].border, 2);
    }
    return;
  }

  struct BtnDef { const char* l1; const char* l2; uint16_t bg; uint16_t border; };
  BtnDef btns[5] = {
    { "ROAST",   "ME",      rgb565(205, 68, 18), rgb565(255, 145, 85) },
    { "TELL 'EM","OFF",     rgb565(175, 22, 32), rgb565(255, 105, 110) },
    { "PRANKS",  "GET HIM!", rgb565(150, 40, 200), rgb565(255, 190, 60) },
    { st.recording ? "SPEAK" : "HECKLE",
      st.recording ? "NOW!!" : "BACK",
      st.recording ? rgb565(225, 20, 35) : rgb565(16, 110, 115),
      st.recording ? rgb565(255, 210, 90) : rgb565(90, 210, 215) },
    { "SETUP",   "& VOL",   rgb565(58, 52, 66),  rgb565(145, 138, 160) }
  };

  for (int i = 0; i < 5; i++) {
    // "TELL 'EM" is 7 chars -> size 2 is 84 px, fits in 92
    drawBarButton(g, mainBtnX(i), 92, btns[i].l1, btns[i].l2, btns[i].bg, btns[i].border, 2);
  }
}

static void drawFaceScreen(Arduino_Canvas* g, const FaceState& st) {
  uint32_t now = millis();
  float tSec = now * 0.001f;

  // Dark shop background (subtly warms up at high rage)
  uint8_t hr, hg, hb;
  getRageRGB(st.rage, hr, hg, hb);
  if (st.rage > 60.0f) {
    float rt = (st.rage - 60.0f) / 40.0f;
    g->fillScreen(rgb565((uint8_t)(14 + rt * 28), 10, 13));
  } else {
    g->fillScreen(rgb565(14, 10, 13));
  }

  // Screen shake on high rage, talking, or eye poke
  int shakeX = 0, shakeY = 0;
  float shakeAmp = 0.0f;
  if (now < st.eyePokeUntilMs) shakeAmp = 6.0f;
  else if (st.rage >= 75.0f)   shakeAmp = (st.rage - 70.0f) * 0.22f;
  else if (st.mouthLevel > 0.35f) shakeAmp = st.mouthLevel * 2.2f;

  // v1.3 prank state
  bool prankOn = prankActive(st, now);
  float pt = prankOn ? prankElapsed(st, now) : 0.0f;
  int recoilY = 0;
  if (prankOn) {
    if (st.prank == PRANK_HORN) {
      shakeAmp = max(shakeAmp, 7.0f * (1.0f - 0.5f * pt / 2.4f));   // heavy screen shake
    } else if (st.prank == PRANK_WRENCH && pt >= 0.55f && pt < 1.15f) {
      recoilY = (int)(sinf((pt - 0.55f) / 0.60f * 3.14159f) * 12.0f); // downward bonk recoil
    } else if (st.prank == PRANK_CAP) {
      if (pt < 0.25f) recoilY = (int)(sinf(pt / 0.25f * 3.14159f) * 5.0f);
      else if (pt >= 1.55f && pt < 1.85f) recoilY = (int)(sinf((pt - 1.55f) / 0.30f * 3.14159f) * 6.0f);
    } else if (st.prank == PRANK_WATER && pt < 0.9f) {
      shakeAmp = max(shakeAmp, 3.0f);
    } else if (st.prank == PRANK_SPLAT && pt < 0.3f) {
      shakeAmp = max(shakeAmp, 4.0f);
    }
  }
  if (shakeAmp > 0.5f) {
    float sk = (prankOn && st.prank == PRANK_HORN) ? now * 0.001f : tSec;
    shakeX = (int)(sinf(sk * 52.0f) * shakeAmp);
    shakeY = (int)(cosf(tSec * 43.0f) * shakeAmp * 0.7f);
  }

  int bobY = (int)(sinf(tSec * 2.8f) * 2.5f);
  // Anchor Hothead sprite centered on ceramic face (face center X in sprite = 62)
  int sx = 240 - 62 + shakeX;
  int sy = 48 + shakeY + bobY + recoilY;
  int fx = sx + 62;
  int cy = 152 + shakeY + bobY;

  // Glowing fiery rage aura behind Hothead
  g->fillEllipse(240 + shakeX, cy, 130, 104, rgb565(hr / 6, hg / 7, hb / 6));
  g->fillEllipse(240 + shakeX, cy, 100, 84,  rgb565(hr / 4, hg / 5, hb / 4));
  if (st.rage > 60.0f) {
    float p = 0.75f + 0.25f * sinf(tSec * 12.0f);
    g->fillEllipse(240 + shakeX, cy, (int)(78 * p), (int)(68 * p), rgb565(hr / 2, hg / 3, hb / 3));
  }

  // Steam / Flame puffs rising from under Hothead's red cap & sides
  updateAndDrawSteam(g, st.rage, sx, sy);

  // Blit the Hothead base sprite (or fallback circle if missing)
  if (s_spriteBuf) {
    if (prankOn && st.prank == PRANK_CAP && s_capMask) {
      drawCapFlipSprite(g, sx, sy, pt, 39, 258);
    } else {
      blitSpriteKeyed(g, sx, sy, 39, 258);
    }
  } else {
    g->fillCircle(240 + shakeX, cy, 88, rgb565(hr, hg, hb));
  }

  // Electric spark arcs shooting off the top spark plug terminal at high rage!
  if (s_spriteBuf && st.rage > 60.0f && !(prankOn && st.prank == PRANK_CAP && pt < 1.55f)) {
    drawTerminalSparks(g, st.rage, sx + 67, sy + 6);
  }

  // Smooth pupil tracking
  s_curLookX += (st.lookTargetX - s_curLookX) * 0.18f;
  s_curLookY += (st.lookTargetY - s_curLookY) * 0.18f;

  // Natural blinking
  bool blinking = false;
  if (now > s_nextBlinkMs && st.mouthLevel < 0.1f && now > st.eyePokeUntilMs) {
    s_blinkEndMs = now + 130;
    s_nextBlinkMs = now + 2600 + random(3400);
  }
  if (now < s_blinkEndMs) blinking = true;

  // Live Comic-Ink Eyes on Hothead's ceramic insulator
  int eyeY = sy + 122;
  int lx = fx - 18, rx = fx + 18;
  bool poked = (now < st.eyePokeUntilMs);
  uint16_t ink = rgb565(18, 12, 10);
  uint16_t ceramicCol = rgb565(252, 224, 176);
  int prankEyes = 0; // 1 squint/blink (water), 2 bug-out (horn), 3 dizzy (wrench), 4 furious glare (splat), 5 startled (cap)
  if (prankOn) {
    switch (st.prank) {
      case PRANK_WATER:  prankEyes = 1; break;
      case PRANK_HORN:   prankEyes = 2; break;
      case PRANK_WRENCH: prankEyes = (pt >= 0.55f) ? 3 : 5; break;
      case PRANK_SPLAT:  prankEyes = 4; break;
      case PRANK_CAP:    prankEyes = 5; break;
      default: break;
    }
  }

  if (prankEyes == 1) {
    // Shocked squint, blinking rapidly as water hits
    bool shut = ((int)(pt * 7.0f) % 3) == 0;
    if (shut) {
      drawThickBar(g, lx - 13, eyeY + 2, lx + 13, eyeY - 1, 4, ink);
      drawThickBar(g, rx - 13, eyeY - 1, rx + 13, eyeY + 2, 4, ink);
    } else {
      g->fillEllipse(lx, eyeY + 2, 14, 8, ink);
      g->fillEllipse(lx, eyeY + 2, 12, 6, rgb565(255, 252, 244));
      g->fillEllipse(rx, eyeY + 2, 14, 8, ink);
      g->fillEllipse(rx, eyeY + 2, 12, 6, rgb565(255, 252, 244));
      g->fillCircle(lx - 3, eyeY + 2, 4, ink);
      g->fillCircle(rx - 3, eyeY + 2, 4, ink);
      // squeezed upper lids
      g->fillRect(lx - 16, eyeY - 12, 32, 9, ceramicCol);
      g->fillRect(rx - 16, eyeY - 12, 32, 9, ceramicCol);
      drawThickBar(g, lx - 14, eyeY - 4, lx + 14, eyeY - 6, 3, ink);
      drawThickBar(g, rx - 14, eyeY - 6, rx + 14, eyeY - 4, 3, ink);
    }
  } else if (prankEyes == 2) {
    // Eyes bugging out HUGE with tiny shocked pupils
    int bug = 22 + (int)(2.0f * sinf(pt * 30.0f));
    g->fillCircle(lx - 2, eyeY, bug + 3, ink);
    g->fillCircle(lx - 2, eyeY, bug, rgb565(255, 255, 250));
    g->fillCircle(rx + 2, eyeY, bug + 3, ink);
    g->fillCircle(rx + 2, eyeY, bug, rgb565(255, 255, 250));
    int jx = (int)(sinf(pt * 40.0f) * 1.5f);
    g->fillCircle(lx - 2 + jx, eyeY, 4, ink);
    g->fillCircle(rx + 2 + jx, eyeY, 4, ink);
    g->fillCircle(lx - 3 + jx, eyeY - 1, 1, RGB565_WHITE);
    g->fillCircle(rx + 1 + jx, eyeY - 1, 1, RGB565_WHITE);
  } else if (prankEyes == 3) {
    // Dizzy / cross-eyed spirals
    for (int e = 0; e < 2; e++) {
      int ex = (e == 0) ? lx : rx;
      g->fillCircle(ex, eyeY, 16, ink);
      g->fillCircle(ex, eyeY, 14, rgb565(255, 252, 244));
      float dir = (e == 0) ? 1.0f : -1.0f;
      int pxp = ex, pyp = eyeY;
      for (int k = 1; k <= 26; k++) {
        float a = dir * (k * 0.55f + pt * 7.0f);
        float rr = k * 0.48f;
        int nx = ex + (int)(cosf(a) * rr);
        int ny = eyeY + (int)(sinf(a) * rr);
        g->drawLine(pxp, pyp, nx, ny, ink);
        pxp = nx; pyp = ny;
      }
    }
  } else if (prankEyes == 5) {
    // Startled wide eyes looking up at the hat
    g->fillEllipse(lx, eyeY, 16, 19, ink);
    g->fillEllipse(lx, eyeY, 14, 17, rgb565(255, 252, 244));
    g->fillEllipse(rx, eyeY, 16, 19, ink);
    g->fillEllipse(rx, eyeY, 14, 17, rgb565(255, 252, 244));
    g->fillCircle(lx, eyeY - 7, 5, ink);
    g->fillCircle(rx, eyeY - 7, 5, ink);
    g->fillCircle(lx - 2, eyeY - 9, 2, RGB565_WHITE);
    g->fillCircle(rx - 2, eyeY - 9, 2, RGB565_WHITE);
  } else if (poked) {
    // Angry "> <" squint when poked in the eye!
    drawThickBar(g, lx - 13, eyeY - 9, lx + 9, eyeY, 5, ink);
    drawThickBar(g, lx + 9, eyeY, lx - 13, eyeY + 9, 5, ink);
    drawThickBar(g, rx + 13, eyeY - 9, rx - 9, eyeY, 5, ink);
    drawThickBar(g, rx - 9, eyeY, rx + 13, eyeY + 9, 5, ink);
  } else if (blinking) {
    drawThickBar(g, lx - 13, eyeY, lx + 13, eyeY, 4, ink);
    drawThickBar(g, rx - 13, eyeY, rx + 13, eyeY, 4, ink);
  } else {
    uint16_t sclera = (st.rage >= 85.0f) ? rgb565(255, 200, 190) : rgb565(255, 252, 244);
    int eyeRx = 13, eyeRy = 16;
    g->fillEllipse(lx, eyeY, eyeRx + 2, eyeRy + 2, ink);
    g->fillEllipse(lx, eyeY, eyeRx, eyeRy, sclera);
    g->fillEllipse(rx, eyeY, eyeRx + 2, eyeRy + 2, ink);
    g->fillEllipse(rx, eyeY, eyeRx, eyeRy, sclera);

    // Touch-tracking pupils
    int pxOff = (int)(s_curLookX * 4.5f);
    int pyOff = (int)(s_curLookY * 3.5f);
    int pupR  = (st.rage >= 85.0f) ? 5 : 6;
    uint16_t iris = (st.rage >= 70.0f) ? rgb565(225, 20, 15) : rgb565(24, 18, 16);

    g->fillCircle(lx + pxOff, eyeY + pyOff, pupR + 1, iris);
    g->fillCircle(lx + pxOff, eyeY + pyOff, pupR - 1, RGB565_BLACK);
    g->fillCircle(lx + pxOff - 2, eyeY + pyOff - 3, 2, RGB565_WHITE);

    g->fillCircle(rx + pxOff, eyeY + pyOff, pupR + 1, iris);
    g->fillCircle(rx + pxOff, eyeY + pyOff, pupR - 1, RGB565_BLACK);
    g->fillCircle(rx + pxOff - 2, eyeY + pyOff - 3, 2, RGB565_WHITE);

    // Slanted angry ceramic eyelids cutting across top of eyes
    int lidDrop = 3 + (int)(st.rage * 0.10f);
    g->fillTriangle(lx - 16, eyeY - 19, lx + 16, eyeY - 19, lx + 16, eyeY - 10 + lidDrop, ceramicCol);
    g->fillTriangle(rx - 16, eyeY - 19, rx + 16, eyeY - 19, rx - 16, eyeY - 10 + lidDrop, ceramicCol);
  }

  // Bold Comic-Ink Eyebrows (bounce with speech amplitude!)
  int browSlope = 5 + (int)(st.rage * 0.11f);
  int browBounce = (int)(st.mouthLevel * 4.5f);
  int browY = eyeY - 17 - browBounce;
  drawThickBar(g, lx - 15, browY - browSlope / 2, lx + 13, browY + browSlope / 2 + 2, 7, ink);
  drawThickBar(g, rx + 15, browY - browSlope / 2, rx - 13, browY + browSlope / 2 + 2, 7, ink);

  // Real-Time RMS Lip-Sync Mouth on ceramic insulator
  int my = sy + 157;
  if (st.mouthLevel > 0.055f) {
    float open = constrain(st.mouthLevel * 1.25f, 0.12f, 1.0f);
    int mw = (int)(38 + open * 24);
    int mh = (int)(12 + open * 24);
    int mx = fx - mw / 2;
    int topY = my - mh / 2 + 2;
    g->fillRoundRect(mx - 3, topY - 3, mw + 6, mh + 6, 8, ink);
    g->fillRoundRect(mx, topY, mw, mh, 6, rgb565(80, 12, 20));
    if (mh > 16) {
      int tw = mw - 12;
      int th = mh / 3;
      g->fillRoundRect(fx - tw / 2, topY + mh - th - 2, tw, th, 4, rgb565(225, 78, 95));
    }
    int teethH = min(7, mh / 3);
    g->fillRoundRect(mx + 4, topY + 2, mw - 8, teethH, 2, rgb565(252, 250, 244));
    if (mh > 28) {
      g->fillRoundRect(mx + 8, topY + mh - 6, mw - 16, 4, 2, rgb565(245, 242, 232));
    }
  } else {
    if (st.rage >= 60.0f) {
      // Gritted angry teeth
      int mw = 48, mh = 14;
      g->fillRoundRect(fx - mw / 2 - 2, my - mh / 2 - 2, mw + 4, mh + 4, 5, ink);
      g->fillRoundRect(fx - mw / 2, my - mh / 2, mw, mh, 4, rgb565(250, 248, 240));
      g->drawFastHLine(fx - mw / 2, my, mw, rgb565(40, 15, 15));
      for (int tx = fx - 16; tx <= fx + 16; tx += 8) {
        g->drawFastVLine(tx, my - mh / 2, mh, rgb565(80, 45, 45));
      }
    } else {
      // Grumpy scowl
      drawThickBar(g, fx - 20, my + 4, fx - 4, my - 1, 5, ink);
      drawThickBar(g, fx - 4, my - 1, fx + 10, my - 1, 5, ink);
      drawThickBar(g, fx + 10, my - 1, fx + 22, my + 4, 5, ink);
    }
  }

  // v1.3 prank overlays (drawn above face, below HUD / banner / buttons)
  if (prankOn) {
    switch (st.prank) {
      case PRANK_WATER:  drawPrankWater(g, st, pt, sx, sy, fx); break;
      case PRANK_HORN:   drawPrankHorn(g, pt, sx, sy, fx); break;
      case PRANK_WRENCH: drawPrankWrench(g, pt, sx, sy); break;
      case PRANK_SPLAT: {
        drawPrankSplat(g, st, pt, fx, sy);
        // furious glare burning through the mess: narrowed red eyes + heavy V brows on top of the splat
        uint16_t* fb = g->getFramebuffer();
        for (int e = 0; e < 2; e++) {
          int ex = (e == 0) ? lx : rx;
          blendEllipse(fb, ex, eyeY + 1, 14, 8, rgb565(255, 235, 225), 30);
          g->drawEllipse(ex, eyeY + 1, 14, 8, ink);
          g->fillCircle(ex, eyeY + 1, 5, rgb565(220, 20, 15));
          g->fillCircle(ex, eyeY + 1, 2, RGB565_BLACK);
        }
        drawThickBar(g, lx - 16, eyeY - 20, lx + 14, eyeY - 7, 7, ink);
        drawThickBar(g, rx + 16, eyeY - 20, rx - 14, eyeY - 7, 7, ink);
        break;
      }
      default: break;
    }
  }

  // Meltdown pulsing warning border
  if (st.rage >= 85.0f || now < st.flashUntilMs) {
    float p = 0.5f + 0.5f * sinf(tSec * 16.0f);
    uint16_t glow = lerpColor(80, 0, 10, 255, 35, 30, p);
    g->drawRect(0, 39, SCREEN_W, 219, glow);
    g->drawRect(1, 40, SCREEN_W - 2, 217, glow);
    g->drawRect(2, 41, SCREEN_W - 4, 215, glow);
  }

  // Recording Live Waveform Overlay
  if (st.recording) {
    uint8_t bars[32];
    audioGetMicBars(bars);
    g->fillRoundRect(60, 198, 360, 54, 10, rgb565(18, 16, 22));
    g->drawRoundRect(60, 198, 360, 54, 10, rgb565(255, 65, 65));
    float elapsed = (now - st.recordStartMs) * 0.001f;
    g->setTextSize(1);
    g->setTextColor(rgb565(255, 220, 90));
    g->setCursor(74, 205);
    g->printf("SPEAK UP, PAL!  %.1fs / %ds", elapsed, AUDIO_MAX_REC_SECS);
    for (int i = 0; i < 32; i++) {
      int bh = max(3, (int)(bars[i] * 0.28f));
      uint16_t bc = (bars[i] > 70) ? rgb565(255, 55, 55) : ((bars[i] > 35) ? rgb565(255, 195, 40) : rgb565(55, 220, 110));
      g->fillRect(74 + i * 10, 246 - bh, 7, bh, bc);
    }
  } else if (st.aiThinking || (st.bannerText.length() > 0 && now < st.bannerUntilMs)) {
    String txt = st.bannerText.length() > 0 ? st.bannerText : "THINKIN' UP A COMEBACK...";
    if (txt.length() > 54) txt = txt.substring(0, 51) + "...";
    g->fillRoundRect(24, 222, 432, 30, 8, rgb565(26, 20, 26));
    g->drawRoundRect(24, 222, 432, 30, 8, rgb565(255, 110, 60));
    g->setTextSize(1);
    g->setTextColor(rgb565(255, 235, 210));
    int tw = txt.length() * 6;
    g->setCursor(max(32, 240 - tw / 2), 233);
    g->print(txt);
  }


  // v1.4 Charger / Unplug / Low-Battery Visual Reactions
  if (st.lowBattWarn) {
    bool pulse = ((now / 320) & 1);
    uint16_t bg = pulse ? rgb565(185, 20, 30) : rgb565(95, 15, 20);
    g->fillRoundRect(10, 46, 88, 24, 6, bg);
    g->drawRoundRect(10, 46, 88, 24, 6, rgb565(255, 95, 95));
    g->setTextSize(1);
    g->setTextColor(RGB565_WHITE);
    g->setCursor(20, 54);
    g->print("LOW BATT!");
  }
  if (st.powerEvent != PWR_EVT_NONE && now < st.powerEventUntilMs) {
    float p = 0.5f + 0.5f * sinf(tSec * 20.0f);
    if (st.powerEvent == PWR_EVT_UNPLUGGED) {
      uint16_t org = lerpColor(180, 65, 10, 255, 155, 30, p);
      g->drawRect(0, 39, SCREEN_W, 219, org);
      g->drawRect(1, 40, SCREEN_W - 2, 217, org);
      g->drawRect(2, 41, SCREEN_W - 4, 215, org);
      // Left: yanked USB plug graphic
      int px = 34, py = 112;
      g->fillRoundRect(px, py, 36, 26, 5, rgb565(60, 62, 70));
      g->drawRoundRect(px, py, 36, 26, 5, rgb565(255, 170, 55));
      g->fillRect(px + 36, py + 5, 14, 5, rgb565(220, 225, 235));
      g->fillRect(px + 36, py + 16, 14, 5, rgb565(220, 225, 235));
      // Cord dangling down
      g->drawLine(px, py + 13, px - 16, py + 28, rgb565(120, 120, 130));
      g->drawLine(px - 16, py + 28, px - 8, py + 52, rgb565(120, 120, 130));
      // Red X over plug
      g->drawLine(px + 4, py - 10, px + 46, py + 34, rgb565(255, 55, 45));
      g->drawLine(px + 5, py - 10, px + 47, py + 34, rgb565(255, 55, 45));
      g->drawLine(px + 46, py - 10, px + 4, py + 34, rgb565(255, 55, 45));
      g->drawLine(px + 47, py - 10, px + 5, py + 34, rgb565(255, 55, 45));
      // Right: jagged orange/yellow lightning bolt
      int bx2 = 412, by2 = 88;
      g->fillTriangle(bx2 + 12, by2, bx2 - 14, by2 + 34, bx2 + 8, by2 + 34, rgb565(255, 165, 25));
      g->fillTriangle(bx2 + 2, by2 + 30, bx2 + 24, by2 + 30, bx2 - 8, by2 + 72, rgb565(255, 220, 50));
      g->setTextSize(1);
      g->setTextColor(rgb565(255, 195, 75));
      g->setCursor(382, 168);
      g->print("UNPLUGGED!");
    } else if (st.powerEvent == PWR_EVT_PLUGGED) {
      uint16_t grn = lerpColor(20, 130, 55, 80, 255, 135, p);
      g->drawRect(0, 39, SCREEN_W, 219, grn);
      g->drawRect(1, 40, SCREEN_W - 2, 217, grn);
      int bx2 = 410, by2 = 90;
      g->fillCircle(bx2 + 6, by2 + 34, 34, rgb565(16, 65, 34));
      g->drawCircle(bx2 + 6, by2 + 34, 34, grn);
      g->fillTriangle(bx2 + 12, by2 + 4, bx2 - 10, by2 + 36, bx2 + 8, by2 + 36, rgb565(90, 255, 140));
      g->fillTriangle(bx2 + 2, by2 + 32, bx2 + 22, by2 + 32, bx2 - 4, by2 + 64, rgb565(180, 255, 110));
      g->setTextSize(1);
      g->setTextColor(rgb565(115, 255, 155));
      g->setCursor(386, 174);
      g->print("CHARGING!");
    }
  }

  drawTopHud(g, st);
  drawBottomBar(g, st);
}

static void drawSettingsScreen(Arduino_GFX* g, const FaceState& st) {
  g->fillScreen(rgb565(16, 14, 18));

  // Header
  g->fillRect(0, 0, SCREEN_W, 40, rgb565(34, 22, 28));
  g->drawFastHLine(0, 40, SCREEN_W, rgb565(255, 70, 45));
  g->setTextSize(2);
  g->setTextColor(rgb565(255, 115, 75));
  g->setCursor(14, 12);
  g->print("HOTHEAD SETTINGS");

  // Back button top-right
  g->fillRoundRect(376, 6, 94, 28, 7, rgb565(200, 48, 35));
  g->setTextColor(RGB565_WHITE);
  g->setCursor(399, 13);
  g->print("BACK");

  auto drawStepperRow = [&](int y, const char* label, const String& valText) {
    g->fillRoundRect(14, y, 452, 38, 8, rgb565(28, 24, 32));
    g->setTextSize(2);
    g->setTextColor(rgb565(235, 225, 220));
    g->setCursor(26, y + 11);
    g->print(label);

    g->fillRoundRect(250, y + 4, 48, 30, 6, rgb565(70, 52, 60));
    g->setCursor(268, y + 11); g->print("-");

    g->setTextColor(rgb565(255, 195, 95));
    g->setCursor(310, y + 11); g->print(valText);

    g->fillRoundRect(408, y + 4, 48, 30, 6, rgb565(70, 52, 60));
    g->setTextColor(RGB565_WHITE);
    g->setCursor(426, y + 11); g->print("+");
  };

  drawStepperRow(48,  "SPEAKER VOL", String(g_cfg.volume) + "%");
  drawStepperRow(92,  "BRIGHTNESS",  String(g_cfg.brightness) + "%");
  drawStepperRow(136, "MIC SENS",    g_cfg.micTrigger ? ("ON  " + String(g_cfg.micSens) + "/10") : "OFF");

  // Row 4: Action buttons
  auto drawActionBtn = [&](int x, int y, int w, int h, const char* txt, uint16_t bg) {
    g->fillRoundRect(x, y, w, h, 8, bg);
    g->drawRoundRect(x, y, w, h, 8, rgb565(175, 165, 180));
    g->setTextSize(1);
    g->setTextColor(RGB565_WHITE);
    int tw = strlen(txt) * 6;
    g->setCursor(x + (w - tw) / 2, y + (h - 8) / 2);
    g->print(txt);
  };

  drawActionBtn(14,  184, 86, 42, g_cfg.micTrigger ? "MIC: ON" : "MIC: OFF",
                g_cfg.micTrigger ? rgb565(24, 115, 58) : rgb565(90, 42, 48));
  drawActionBtn(105, 184, 86, 42, "TEST SPK",  rgb565(170, 75, 20));
  drawActionBtn(196, 184, 88, 42, "CALIBRATE", rgb565(22, 110, 155));
  drawActionBtn(289, 184, 86, 42, "RESET",     rgb565(135, 35, 45));
  drawActionBtn(380, 184, 86, 42, "FLIP 180",  rgb565(62, 58, 78));

  // Wi-Fi & Setup AP card at bottom
  g->fillRoundRect(14, 236, 452, 74, 8, rgb565(24, 22, 30));
  g->drawRoundRect(14, 236, 452, 74, 8, rgb565(80, 120, 150));

  g->setTextSize(1);
  g->setTextColor(rgb565(155, 220, 255));
  g->setCursor(26, 248);
  g->print("WI-FI / AI SETUP PORTAL:");
  g->setTextColor(RGB565_WHITE);
  g->setCursor(26, 264);
  g->print("Status: " + webPortalGetStatusText());
  g->setCursor(26, 280);
  g->print("URL: " + webPortalGetUrl());
  g->setTextColor(rgb565(190, 180, 175));
  g->setCursor(26, 294);
  g->printf("Clips: %d baked  |  SD: %s", clipBankTotalCount(), st.sdReady ? "READY" : "NONE");

  drawActionBtn(334, 252, 122, 42, st.apActive ? "STOP SETUP AP" : "START SETUP AP",
                st.apActive ? rgb565(180, 95, 18) : rgb565(20, 105, 130));
}

static void drawCalibrateScreen(Arduino_GFX* g, const FaceState& st) {
  g->fillScreen(rgb565(14, 16, 22));
  static const int16_t cx[4] = { 36, 444, 444, 36 };
  static const int16_t cy[4] = { 36, 36, 284, 284 };
  static const char* lbl[4]  = { "TOP-LEFT (1/4)", "TOP-RIGHT (2/4)", "BOTTOM-RIGHT (3/4)", "BOTTOM-LEFT (4/4)" };
  uint8_t step = st.calStep & 3;
  int16_t tx = cx[step], ty = cy[step];

  g->setTextSize(2);
  g->setTextColor(rgb565(255, 185, 70));
  g->setCursor(105, 115);
  g->print("TOUCH CALIBRATION");
  g->setTextSize(2);
  g->setTextColor(RGB565_WHITE);
  g->setCursor(115, 150);
  g->print("Tap the yellow target:");
  g->setTextColor(rgb565(90, 235, 255));
  g->setCursor(145, 184);
  g->print(lbl[step]);

  g->drawCircle(tx, ty, 20, rgb565(255, 210, 40));
  g->drawCircle(tx, ty, 12, rgb565(255, 90, 40));
  g->fillCircle(tx, ty, 4, RGB565_WHITE);
  g->drawFastHLine(tx - 26, ty, 53, rgb565(255, 220, 60));
  g->drawFastVLine(tx, ty - 26, 53, rgb565(255, 220, 60));
}


// ---------------------------------------------------------------------------
// v1.4 Scaled Hothead Sprite Helper (for Weather avatar & Mini-Games)
// ---------------------------------------------------------------------------
// Draws Hothead's angry eyes, furrowed eyebrows & scowl on a scaled sprite
static void drawMiniHotheadFace(Arduino_GFX* g, int dstX, int dstY, float scale, float rage) {
  int cx   = dstX + (int)(66.0f * scale);
  int eyeY = dstY + (int)(122.0f * scale);
  int sep  = max(5, (int)(18.0f * scale));
  int er   = max(4, (int)(12.0f * scale));
  int pr   = max(2, (int)(5.0f * scale));
  int lx   = cx - sep, rx = cx + sep;

  // Eyes (white sclera + dark outline + pupils)
  g->fillCircle(lx, eyeY, er, RGB565_WHITE);
  g->drawCircle(lx, eyeY, er, rgb565(20, 14, 16));
  g->fillCircle(rx, eyeY, er, RGB565_WHITE);
  g->drawCircle(rx, eyeY, er, rgb565(20, 14, 16));
  g->fillCircle(lx + 1, eyeY + 1, pr, rgb565(18, 12, 16));
  g->fillCircle(rx - 1, eyeY + 1, pr, rgb565(18, 12, 16));

  // Angry V-eyebrows
  int bw = max(6, (int)(17.0f * scale));
  int drop = max(3, (int)((6.0f + rage * 0.06f) * scale));
  int by = eyeY - er - max(2, (int)(3.0f * scale));
  for (int t = 0; t < max(2, (int)(4.0f * scale)); t++) {
    g->drawLine(lx - bw / 2, by + t, lx + bw / 2 + 2, by + drop + t, rgb565(24, 14, 16));
    g->drawLine(rx + bw / 2, by + t, rx - bw / 2 - 2, by + drop + t, rgb565(24, 14, 16));
  }

  // Angry scowl / open mouth
  int mw = max(12, (int)(38.0f * scale));
  int mh = max(5,  (int)((12.0f + rage * 0.08f) * scale));
  int my = dstY + (int)(152.0f * scale);
  g->fillRoundRect(cx - mw / 2, my, mw, mh, max(2, mh / 3), rgb565(155, 22, 34));
  g->drawRoundRect(cx - mw / 2, my, mw, mh, max(2, mh / 3), rgb565(20, 12, 14));
  // Top teeth strip
  int th = max(2, mh / 3);
  g->fillRect(cx - mw / 2 + 2, my + 1, mw - 4, th, RGB565_WHITE);
}

static void blitSpriteScaled(Arduino_Canvas* canvas, int dstX, int dstY, float scale, int clipTop, int clipBottom) {
  if (!s_spriteBuf || !canvas || scale <= 0.05f) return;
  uint16_t* fb = canvas->getFramebuffer();
  if (!fb) return;
  int dw = (int)(s_spriteW * scale);
  int dh = (int)(s_spriteH * scale);
  float inv = 1.0f / scale;
  for (int dy = 0; dy < dh; dy++) {
    int py = dstY + dy;
    if (py < clipTop || py >= clipBottom) continue;
    int sy = (int)(dy * inv);
    if (sy >= (int)s_spriteH) sy = s_spriteH - 1;
    const uint16_t* srcRow = s_spriteBuf + (size_t)sy * s_spriteW;
    uint16_t* dstRow = fb + (size_t)py * SCREEN_W;
    for (int dx = 0; dx < dw; dx++) {
      int px = dstX + dx;
      if (px < 0 || px >= SCREEN_W) continue;
      int sx = (int)(dx * inv);
      if (sx >= (int)s_spriteW) sx = s_spriteW - 1;
      uint16_t c = srcRow[sx];
      if (c != 0x0000) dstRow[px] = c;
    }
  }
}

static void drawWeatherIcon(Arduino_GFX* g, int cx, int cy, int code) {
  if (code == 0 || code == 1) {
    // Bright sun
    g->fillCircle(cx, cy, 14, rgb565(255, 205, 45));
    for (int k = 0; k < 8; k++) {
      float a = k * 0.7854f;
      g->drawLine(cx + (int)(cosf(a) * 18), cy + (int)(sinf(a) * 18),
                  cx + (int)(cosf(a) * 24), cy + (int)(sinf(a) * 24), rgb565(255, 220, 70));
    }
  } else if (code == 2) {
    // Sun behind cloud
    g->fillCircle(cx - 8, cy - 8, 11, rgb565(255, 200, 40));
    g->fillCircle(cx - 4, cy + 4, 11, rgb565(195, 205, 220));
    g->fillCircle(cx + 9, cy + 2, 13, rgb565(210, 220, 232));
    g->fillRoundRect(cx - 16, cy + 4, 38, 13, 6, rgb565(205, 215, 228));
  } else if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) {
    // Rain cloud
    g->fillCircle(cx - 8, cy - 4, 11, rgb565(130, 145, 165));
    g->fillCircle(cx + 6, cy - 6, 13, rgb565(150, 165, 185));
    g->fillRoundRect(cx - 18, cy - 2, 38, 12, 6, rgb565(140, 155, 175));
    for (int i = -10; i <= 10; i += 10) {
      g->drawLine(cx + i, cy + 14, cx + i - 3, cy + 22, rgb565(80, 190, 255));
      g->drawLine(cx + i + 1, cy + 14, cx + i - 2, cy + 22, rgb565(80, 190, 255));
    }
  } else if ((code >= 71 && code <= 77) || code == 85 || code == 86) {
    // Snow cloud
    g->fillCircle(cx - 8, cy - 4, 11, rgb565(165, 180, 200));
    g->fillCircle(cx + 6, cy - 6, 13, rgb565(185, 200, 220));
    g->fillRoundRect(cx - 18, cy - 2, 38, 12, 6, rgb565(175, 190, 210));
    for (int i = -11; i <= 11; i += 11) {
      g->fillCircle(cx + i, cy + 18, 2, RGB565_WHITE);
    }
  } else if (code >= 95) {
    // Thunderstorm
    g->fillCircle(cx - 8, cy - 5, 11, rgb565(90, 96, 112));
    g->fillCircle(cx + 6, cy - 7, 13, rgb565(105, 112, 128));
    g->fillRoundRect(cx - 18, cy - 3, 38, 12, 6, rgb565(95, 102, 118));
    g->fillTriangle(cx + 2, cy + 8, cx - 7, cy + 18, cx + 2, cy + 18, rgb565(255, 225, 50));
    g->fillTriangle(cx - 1, cy + 16, cx + 7, cy + 16, cx - 4, cy + 26, rgb565(255, 200, 35));
  } else {
    // Overcast / Fog
    g->fillCircle(cx - 8, cy, 11, rgb565(150, 160, 175));
    g->fillCircle(cx + 7, cy - 2, 13, rgb565(170, 180, 195));
    g->fillRoundRect(cx - 18, cy + 2, 38, 12, 6, rgb565(160, 170, 185));
  }
}

static void drawWeatherScreen(Arduino_Canvas* g, const FaceState& st) {
  g->fillScreen(rgb565(14, 13, 18));

  // Header
  g->fillRect(0, 0, SCREEN_W, 36, rgb565(24, 20, 28));
  g->drawFastHLine(0, 36, SCREEN_W, rgb565(65, 130, 170));
  g->setTextSize(2);
  g->setTextColor(rgb565(105, 215, 255));
  g->setCursor(12, 10);
  {
    String place = g_cfg.wxPlace;
    place.trim();
    place.toUpperCase();
    if (place.length() == 0) place = "HOTHEAD 3.5 WEATHER";
    if (place.length() > 18) place = place.substring(0, 18);
    g->print(place);
  }

  // Status right
  g->setTextSize(1);
  g->setTextColor(st.wifiConnected ? rgb565(105, 235, 155) : rgb565(255, 125, 90));
  g->setCursor(322, 14);
  g->print(st.wifiConnected ? "LIVE WI-FI" : "OFFLINE");
  g->fillRoundRect(412, 7, 58, 22, 5, st.usbPlugged ? rgb565(20, 95, 52) : rgb565(45, 38, 44));
  g->setTextColor(RGB565_WHITE);
  g->setCursor(425, 14);
  if (st.batteryPct >= 0) g->printf("%d%%", st.batteryPct);
  else g->print("USB");

  // Clock Card (left top)
  g->fillRoundRect(12, 44, 272, 78, 10, rgb565(22, 20, 30));
  g->drawRoundRect(12, 44, 272, 78, 10, rgb565(65, 90, 120));
  char timeBuf[16];
  if (st.clock.valid) {
    snprintf(timeBuf, sizeof(timeBuf), "%d:%02d", st.clock.hour12, st.clock.minute);
  } else {
    snprintf(timeBuf, sizeof(timeBuf), "--:--");
  }
  g->setTextSize(5);
  g->setTextColor(RGB565_WHITE);
  g->setCursor(26, 54);
  g->print(timeBuf);
  int amX = 26 + (int)strlen(timeBuf) * 30 + 6;
  g->setTextSize(2);
  g->setTextColor(rgb565(255, 185, 75));
  g->setCursor(min(226, amX), 72);
  g->print(st.clock.valid ? (st.clock.isPM ? "PM" : "AM") : "");

  g->setTextSize(2);
  g->setTextColor(rgb565(155, 205, 235));
  g->setCursor(26, 100);
  g->print(st.clock.dateLine);

  // Weather Card (left bottom)
  g->fillRoundRect(12, 128, 272, 82, 10, rgb565(22, 20, 30));
  g->drawRoundRect(12, 128, 272, 82, 10, rgb565(85, 125, 155));
  if (st.weather.valid) {
    drawWeatherIcon(g, 48, 162, st.weather.weatherCode);
    char tempStr[12];
    snprintf(tempStr, sizeof(tempStr), "%.0f", st.weather.tempF);
    g->setTextSize(4);
    g->setTextColor(rgb565(255, 215, 95));
    g->setCursor(84, 138);
    g->print(tempStr);
    int degX = 84 + (int)strlen(tempStr) * 24 + 4;
    g->drawCircle(degX, 143, 3, rgb565(255, 215, 95));
    g->setTextSize(2);
    g->setCursor(degX + 7, 140);
    g->print("F");

    g->setTextSize(1);
    g->setTextColor(rgb565(190, 225, 250));
    g->setCursor(84, 174);
    g->print(st.weather.condition);

    g->setTextColor(rgb565(215, 210, 215));
    g->setCursor(24, 194);
    g->printf("FEELS %.0f  HI %.0f  LO %.0f  WIND %.0fMPH",
              st.weather.feelsLikeF, st.weather.highF, st.weather.lowF, st.weather.windMph);
  } else {
    g->setTextSize(2);
    g->setTextColor(rgb565(255, 165, 85));
    g->setCursor(28, 150);
    g->print(st.weather.fetching ? "FETCHING..." : st.weather.condition);
    g->setTextSize(1);
    g->setTextColor(rgb565(180, 175, 185));
    g->setCursor(28, 182);
    g->print("Tap REFRESH once Wi-Fi connects");
  }

  // Mini Hothead Avatar Card (right)
  g->fillRoundRect(292, 44, 176, 166, 10, rgb565(26, 18, 24));
  g->drawRoundRect(292, 44, 176, 166, 10, rgb565(255, 95, 55));
  if (s_spriteBuf) {
    float sc = 0.56f;
    int dw = (int)(s_spriteW * sc);
    int dh = (int)(s_spriteH * sc);
    int hx = 292 + (176 - dw) / 2;
    int hy = 48 + max(0, (142 - dh) / 2);
    blitSpriteScaled(g, hx, hy, sc, 46, 194);
    drawMiniHotheadFace(g, hx, hy, sc, 45.0f);
  }
  g->setTextSize(1);
  g->setTextColor(rgb565(255, 185, 110));
  g->setCursor(338, 196);
  g->print("TAP TO HECKLE");

  // Grumpy Weather Heckle Banner
  g->fillRoundRect(12, 216, 456, 34, 8, rgb565(32, 22, 26));
  g->drawRoundRect(12, 216, 456, 34, 8, rgb565(255, 115, 55));
  String hk = String(st.weather.heckle);
  if (hk.length() > 68) hk = hk.substring(0, 65) + "...";
  g->setTextSize(1);
  g->setTextColor(rgb565(255, 235, 200));
  int hkw = hk.length() * 6;
  g->setCursor(max(20, 240 - hkw / 2), 229);
  g->print(hk);

  // Bottom bar: 3 big buttons
  g->fillRect(0, 258, SCREEN_W, 62, rgb565(18, 14, 17));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(70, 35, 38));
  drawBarButton(g,   8, 150, "BACK",    "TO FACE",  rgb565(185, 52, 32), rgb565(255, 140, 95), 2);
  drawBarButton(g, 165, 150, "REFRESH", "WEATHER",  rgb565(18, 105, 145), rgb565(95, 215, 255), 2);
  drawBarButton(g, 322, 150, "GAMES",   "ARCADE",   rgb565(125, 38, 175), rgb565(245, 190, 75), 2);
}

static void drawGamesPickerScreen(Arduino_Canvas* g, const FaceState& st) {
  (void)st;
  g->fillScreen(rgb565(14, 12, 18));

  // Header
  g->fillRect(0, 0, SCREEN_W, 38, rgb565(32, 18, 42));
  g->drawFastHLine(0, 38, SCREEN_W, rgb565(230, 165, 65));
  g->setTextSize(2);
  g->setTextColor(rgb565(255, 205, 85));
  g->setCursor(14, 11);
  g->print("HOTHEAD ARCADE");

  g->fillRoundRect(376, 6, 94, 26, 7, rgb565(195, 48, 35));
  g->setTextColor(RGB565_WHITE);
  g->setCursor(399, 12);
  g->print("BACK");

  // Card 1: WHACK-A-SPARK
  g->fillRoundRect(16, 48, 216, 198, 12, rgb565(26, 22, 34));
  g->drawRoundRect(16, 48, 216, 198, 12, rgb565(255, 205, 55));
  g->drawRoundRect(17, 49, 214, 196, 11, rgb565(255, 205, 55));
  // Spark bolt graphic
  g->fillCircle(124, 104, 34, rgb565(48, 38, 18));
  g->drawCircle(124, 104, 34, rgb565(255, 215, 60));
  g->fillTriangle(129, 74, 106, 107, 126, 107, rgb565(255, 225, 65));
  g->fillTriangle(120, 102, 142, 102, 116, 134, rgb565(90, 235, 255));
  g->setTextSize(2);
  g->setTextColor(rgb565(255, 220, 85));
  g->setCursor(46, 150);
  g->print("WHACK-A-SPARK");
  g->setTextSize(1);
  g->setTextColor(rgb565(215, 205, 220));
  g->setCursor(40, 178);
  g->print("30s arcade! Tap sparks fast!");
  g->fillRoundRect(54, 204, 140, 28, 7, rgb565(46, 36, 22));
  g->setTextColor(rgb565(255, 215, 90));
  g->setCursor(80, 214);
  g->printf("BEST SCORE: %u", g_cfg.hsSpark);

  // Card 2: HOTHEAD BLACKJACK
  g->fillRoundRect(248, 48, 216, 198, 12, rgb565(18, 34, 28));
  g->drawRoundRect(248, 48, 216, 198, 12, rgb565(75, 225, 135));
  g->drawRoundRect(249, 49, 214, 196, 11, rgb565(75, 225, 135));
  // Mini fanned playing cards
  g->fillRoundRect(318, 72, 42, 58, 5, RGB565_WHITE);
  g->drawRoundRect(318, 72, 42, 58, 5, rgb565(40, 40, 45));
  g->setTextSize(2);
  g->setTextColor(rgb565(20, 20, 28));
  g->setCursor(326, 78);
  g->print("A");
  g->fillTriangle(339, 102, 330, 115, 348, 115, rgb565(20, 20, 28));
  g->fillRoundRect(352, 80, 42, 58, 5, RGB565_WHITE);
  g->drawRoundRect(352, 80, 42, 58, 5, rgb565(40, 40, 45));
  g->setTextColor(rgb565(215, 30, 35));
  g->setCursor(360, 86);
  g->print("K");
  g->fillCircle(368, 114, 5, rgb565(215, 30, 35));
  g->fillCircle(376, 114, 5, rgb565(215, 30, 35));
  g->fillTriangle(363, 116, 381, 116, 372, 128, rgb565(215, 30, 35));

  g->setTextSize(2);
  g->setTextColor(rgb565(100, 245, 155));
  g->setCursor(302, 150);
  g->print("BLACKJACK");
  g->setTextSize(1);
  g->setTextColor(rgb565(205, 225, 215));
  g->setCursor(278, 178);
  g->print("Beat Hothead the crooked dealer!");
  g->fillRoundRect(286, 204, 140, 28, 7, rgb565(20, 52, 36));
  g->setTextColor(rgb565(115, 250, 165));
  g->setCursor(316, 214);
  g->printf("CHIPS: $%ld", (long)g_cfg.bjChips);

  // Bottom bar
  g->fillRect(0, 258, SCREEN_W, 62, rgb565(18, 14, 17));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(70, 35, 38));
  drawBarButton(g,   8, 228, "BACK TO FACE", "",        rgb565(185, 52, 32), rgb565(255, 140, 95), 2);
  drawBarButton(g, 244, 228, "CLOCK & WX",   "",        rgb565(18, 105, 145), rgb565(95, 215, 255), 2);
}

static void drawSparkGameScreen(Arduino_Canvas* g, const FaceState& st) {
  (void)st;
  uint32_t now = millis();
  const SparkGameState& sg = g_sparkGame;

  // Background warms up as Hothead's rage climbs
  uint8_t bgR = (uint8_t)(14 + (sg.gameRage / 100.0f) * 34);
  g->fillScreen(rgb565(bgR, 12, 18));

  // Top HUD
  g->fillRect(0, 0, SCREEN_W, 38, rgb565(24, 18, 28));
  g->drawFastHLine(0, 38, SCREEN_W, rgb565(255, 195, 50));

  g->setTextSize(2);
  g->setTextColor(rgb565(255, 225, 80));
  g->setCursor(10, 11);
  g->printf("PTS:%u", sg.score);

  if (sg.combo > 1) {
    g->fillRoundRect(128, 7, 46, 24, 6, rgb565(190, 60, 20));
    g->setTextColor(RGB565_WHITE);
    g->setCursor(138, 11);
    g->printf("x%u", sg.combo);
  }

  int secsLeft = 0;
  if (sg.running && !sg.gameOver) {
    uint32_t el = (now >= sg.startMs) ? (now - sg.startMs) : 0;
    secsLeft = (el < sg.durationMs) ? (int)((sg.durationMs - el + 999) / 1000) : 0;
  }
  g->setTextColor(secsLeft <= 5 ? rgb565(255, 65, 65) : rgb565(100, 235, 255));
  g->setCursor(192, 11);
  g->printf("%2ds", secsLeft);

  g->setTextSize(1);
  g->setTextColor(rgb565(200, 195, 210));
  g->setCursor(268, 15);
  g->printf("BEST:%u", sg.highScore);

  // EXIT button top right
  g->fillRoundRect(414, 6, 58, 26, 6, rgb565(165, 38, 42));
  g->setTextSize(2);
  g->setTextColor(RGB565_WHITE);
  g->setCursor(420, 11);
  g->print("EXIT");

  // Center Hothead sprite (shakes when gameRage > 60)
  int shX = (sg.gameRage > 60.0f) ? (int)(sinf(now * 0.05f) * 3.0f) : 0;
  if (s_spriteBuf) {
    float sc = 0.62f;
    int dw = (int)(s_spriteW * sc);
    int dh = (int)(s_spriteH * sc);
    int hx = 240 - dw / 2 + shX;
    int hy = 46 + max(0, (162 - dh) / 2);
    blitSpriteScaled(g, hx, hy, sc, 40, 216);
    drawMiniHotheadFace(g, hx, hy, sc, sg.gameRage);
  }

  // Mini rage bar below Hothead
  int rx = 166, ry = 216, rw = 148, rh = 16;
  g->fillRoundRect(rx, ry, rw, rh, 5, rgb565(40, 26, 30));
  int fw = (int)((rw - 4) * constrain(sg.gameRage / 100.0f, 0.0f, 1.0f));
  uint8_t rr, gg, bb;
  getRageRGB(sg.gameRage, rr, gg, bb);
  if (fw > 2) g->fillRoundRect(rx + 2, ry + 2, fw, rh - 4, 3, rgb565(rr, gg, bb));
  g->drawRoundRect(rx, ry, rw, rh, 5, rgb565(160, 110, 110));
  g->setTextSize(1);
  g->setTextColor(rgb565(255, 200, 150));
  g->setCursor(204, 236);
  g->printf("RAGE: %d%%", (int)sg.gameRage);

  // Draw the 8 spark zones
  for (int i = 0; i < kSparkSlots; i++) {
    const SparkSlot& sl = sg.slots[i];
    if (sl.active) {
      float lifeFrac = 1.0f;
      if (sl.expireMs > sl.spawnMs && now < sl.expireMs) {
        lifeFrac = (float)(sl.expireMs - now) / (float)(sl.expireMs - sl.spawnMs);
      }
      int ringR = 14 + (int)(18.0f * lifeFrac);
      uint16_t mainCol = (sl.colorType == 0) ? rgb565(255, 225, 45) : rgb565(75, 235, 255);
      uint16_t glowCol = (sl.colorType == 0) ? rgb565(255, 130, 20) : rgb565(30, 130, 220);
      g->fillCircle(sl.x, sl.y, 24, rgb565(42, 34, 22));
      g->drawCircle(sl.x, sl.y, ringR, mainCol);
      g->drawCircle(sl.x, sl.y, ringR - 1, glowCol);
      // Jagged electric bolt
      g->fillTriangle(sl.x + 3, sl.y - 18, sl.x - 12, sl.y + 2, sl.x + 3, sl.y + 2, mainCol);
      g->fillTriangle(sl.x - 2, sl.y - 1, sl.x + 12, sl.y - 1, sl.x - 4, sl.y + 18, RGB565_WHITE);
    } else if (now < sl.hitFlashUntilMs) {
      g->drawCircle(sl.x, sl.y, 26, rgb565(90, 255, 145));
      g->setTextSize(2);
      g->setTextColor(rgb565(120, 255, 160));
      g->setCursor(sl.x - 18, sl.y - 8);
      g->printf("+%d", sl.lastPts);
    } else {
      // Faint socket ring so player sees the 8 zones
      g->drawCircle(sl.x, sl.y, 18, rgb565(38, 32, 46));
    }
  }

  // Banner at bottom during active play
  if (!sg.gameOver) {
    g->fillRoundRect(16, 274, 448, 32, 8, rgb565(26, 20, 28));
    g->drawRoundRect(16, 274, 448, 32, 8, rgb565(255, 155, 45));
    g->setTextSize(1);
    g->setTextColor(rgb565(255, 235, 195));
    int tw = (int)strlen(sg.banner) * 6;
    g->setCursor(max(24, 240 - tw / 2), 286);
    g->print(sg.banner);
  } else {
    // Game Over Modal + Bottom Buttons
    g->fillRoundRect(46, 62, 388, 174, 12, rgb565(22, 16, 26));
    g->drawRoundRect(46, 62, 388, 174, 12, sg.newHighScore ? rgb565(80, 245, 140) : rgb565(255, 85, 55));
    g->setTextSize(3);
    g->setTextColor(sg.newHighScore ? rgb565(100, 255, 155) : rgb565(255, 95, 70));
    const char* title = sg.newHighScore ? "NEW RECORD!" : (sg.meltdownLoss ? "MELTDOWN!" : "TIME'S UP!");
    int tw = (int)strlen(title) * 18;
    g->setCursor(240 - tw / 2, 78);
    g->print(title);

    g->setTextSize(2);
    g->setTextColor(RGB565_WHITE);
    g->setCursor(110, 122);
    g->printf("SCORE: %u   BEST: %u", sg.score, sg.highScore);

    g->fillRoundRect(62, 166, 356, 48, 8, rgb565(36, 24, 30));
    g->drawRoundRect(62, 166, 356, 48, 8, rgb565(255, 140, 60));
    g->setTextSize(1);
    g->setTextColor(rgb565(255, 235, 200));
    int bw2 = (int)strlen(sg.banner) * 6;
    g->setCursor(max(70, 240 - bw2 / 2), 186);
    g->print(sg.banner);

    g->fillRect(0, 258, SCREEN_W, 62, rgb565(18, 14, 17));
    g->drawFastHLine(0, 258, SCREEN_W, rgb565(70, 35, 38));
    drawBarButton(g,   8, 150, "PLAY",   "AGAIN",   rgb565(24, 130, 68),  rgb565(100, 245, 155), 2);
    drawBarButton(g, 165, 150, "ARCADE", "MENU",    rgb565(125, 38, 175), rgb565(245, 190, 75),  2);
    drawBarButton(g, 322, 150, "BACK",   "TO FACE", rgb565(185, 52, 32),  rgb565(255, 140, 95),  2);
  }
}

static void drawPlayingCard(Arduino_GFX* g, int x, int y, const BjCard& c, bool faceDown) {
  const int w = 48, h = 68;
  if (faceDown) {
    g->fillRoundRect(x, y, w, h, 6, rgb565(155, 24, 34));
    g->drawRoundRect(x, y, w, h, 6, RGB565_WHITE);
    g->drawRoundRect(x + 4, y + 4, w - 8, h - 8, 4, rgb565(255, 195, 85));
    for (int i = 8; i < w - 8; i += 8) {
      g->drawLine(x + i, y + 6, x + 6, y + i, rgb565(205, 55, 65));
      g->drawLine(x + w - 6, y + i, x + i, y + h - 6, rgb565(205, 55, 65));
    }
    return;
  }
  g->fillRoundRect(x, y, w, h, 6, rgb565(248, 246, 240));
  g->drawRoundRect(x, y, w, h, 6, rgb565(50, 50, 58));

  bool isRed = (c.suit == 1 || c.suit == 2);
  uint16_t col = isRed ? rgb565(215, 25, 35) : rgb565(22, 22, 30);

  const char* rStr = "?";
  static const char* kRanks[14] = { "", "A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K" };
  if (c.rank >= 1 && c.rank <= 13) rStr = kRanks[c.rank];

  g->setTextSize(2);
  g->setTextColor(col);
  g->setCursor(x + 5, y + 6);
  g->print(rStr);

  // Drawn vector suit in center-bottom of card
  int sx = x + 24, sy = y + 42;
  if (c.suit == 0) { // Spades
    g->fillTriangle(sx, sy - 12, sx - 10, sy + 2, sx + 10, sy + 2, col);
    g->fillCircle(sx - 5, sy + 3, 5, col);
    g->fillCircle(sx + 5, sy + 3, 5, col);
    g->fillTriangle(sx, sy + 3, sx - 5, sy + 12, sx + 5, sy + 12, col);
  } else if (c.suit == 1) { // Hearts
    g->fillCircle(sx - 5, sy - 4, 5, col);
    g->fillCircle(sx + 5, sy - 4, 5, col);
    g->fillTriangle(sx - 10, sy - 2, sx + 10, sy - 2, sx, sy + 12, col);
  } else if (c.suit == 2) { // Diamonds
    g->fillTriangle(sx, sy - 12, sx - 9, sy, sx + 9, sy, col);
    g->fillTriangle(sx - 9, sy, sx + 9, sy, sx, sy + 12, col);
  } else { // Clubs
    g->fillCircle(sx, sy - 6, 5, col);
    g->fillCircle(sx - 6, sy + 2, 5, col);
    g->fillCircle(sx + 6, sy + 2, 5, col);
    g->fillTriangle(sx, sy + 2, sx - 5, sy + 12, sx + 5, sy + 12, col);
  }
}

static void drawBlackjackScreen(Arduino_Canvas* g, const FaceState& st) {
  (void)st;
  const BlackjackState& bj = g_bjGame;

  // Casino-shop dark felt background
  g->fillScreen(rgb565(12, 30, 24));

  // Header
  g->fillRect(0, 0, SCREEN_W, 36, rgb565(18, 22, 26));
  g->drawFastHLine(0, 36, SCREEN_W, rgb565(80, 210, 130));
  g->setTextSize(2);
  g->setTextColor(rgb565(255, 210, 80));
  g->setCursor(10, 10);
  g->print("HOTHEAD 21");

  g->fillRoundRect(190, 6, 152, 24, 6, rgb565(20, 65, 42));
  g->setTextColor(rgb565(120, 255, 165));
  g->setCursor(200, 10);
  g->printf("CHIPS:$%ld", (long)bj.chips);

  g->fillRoundRect(352, 6, 118, 24, 6, rgb565(75, 45, 22));
  g->setTextColor(rgb565(255, 215, 100));
  g->setCursor(362, 10);
  g->printf("BET:$%ld", (long)bj.bet);

  // Dealer area (left: mini Hothead dealer avatar; right: dealer cards)
  g->fillRoundRect(10, 42, 84, 78, 8, rgb565(26, 18, 24));
  g->drawRoundRect(10, 42, 84, 78, 8, rgb565(255, 95, 55));
  if (s_spriteBuf) {
    blitSpriteScaled(g, 20, 44, 0.34f, 44, 118);
    drawMiniHotheadFace(g, 20, 44, 0.34f, bj.outcome > 0 ? 85.0f : 35.0f);
  }
  int dt = bjHandTotal(bj.dealer, bj.dealerCount, bj.dealerHoleHidden);
  g->setTextSize(1);
  g->setTextColor(rgb565(255, 180, 130));
  g->setCursor(104, 46);
  if (bj.dealerHoleHidden) g->printf("DEALER: %d + ?", dt);
  else                     g->printf("DEALER: %d", dt);

  int cardStep = (bj.dealerCount > 5) ? 40 : 54;
  for (uint8_t i = 0; i < bj.dealerCount; i++) {
    drawPlayingCard(g, 104 + i * cardStep, 56, bj.dealer[i], bj.dealerHoleHidden && i == 1);
  }

  // Player area
  int pt = bjHandTotal(bj.player, bj.playerCount, false);
  g->fillRoundRect(10, 132, 84, 68, 8, rgb565(18, 44, 34));
  g->drawRoundRect(10, 132, 84, 68, 8, rgb565(90, 215, 145));
  g->setTextSize(1);
  g->setTextColor(rgb565(150, 235, 185));
  g->setCursor(26, 144);
  g->print("YOUR HAND");
  g->setTextSize(3);
  g->setTextColor(pt > 21 ? rgb565(255, 75, 75) : RGB565_WHITE);
  g->setCursor(pt >= 10 ? 32 : 42, 162);
  g->printf("%d", pt);

  int pStep = (bj.playerCount > 5) ? 40 : 54;
  for (uint8_t i = 0; i < bj.playerCount; i++) {
    drawPlayingCard(g, 104 + i * pStep, 132, bj.player[i], false);
  }

  // Trash-Talk Banner
  uint16_t bCol = rgb565(255, 165, 55);
  if (bj.outcome == 1 || bj.outcome == 2) bCol = rgb565(85, 245, 145);
  else if (bj.outcome == -1)              bCol = rgb565(255, 70, 75);
  g->fillRoundRect(10, 210, 460, 38, 8, rgb565(24, 18, 26));
  g->drawRoundRect(10, 210, 460, 38, 8, bCol);
  g->setTextSize(2);
  g->setTextColor(RGB565_WHITE);
  int tw = (int)strlen(bj.banner) * 12;
  if (tw > 440) {
    g->setTextSize(1);
    tw = (int)strlen(bj.banner) * 6;
    g->setCursor(max(18, 240 - tw / 2), 225);
  } else {
    g->setCursor(max(18, 240 - tw / 2), 221);
  }
  g->print(bj.banner);

  // Bottom bar: 5 buttons (HIT | STAND | DOUBLE | NEW HAND | BACK)
  g->fillRect(0, 258, SCREEN_W, 62, rgb565(16, 14, 18));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(70, 120, 90));
  bool active = (bj.phase == BJ_PLAYING);
  drawBarButton(g, mainBtnX(0), 92, "HIT",    "",     active ? rgb565(22, 135, 70)  : rgb565(42, 46, 48), active ? rgb565(100, 245, 155) : rgb565(90, 95, 100), 2);
  drawBarButton(g, mainBtnX(1), 92, "STAND",  "",     active ? rgb565(185, 95, 20)  : rgb565(42, 46, 48), active ? rgb565(255, 195, 85)  : rgb565(90, 95, 100), 2);
  drawBarButton(g, mainBtnX(2), 92, "DOUBLE", "2X",   active ? rgb565(135, 40, 175) : rgb565(42, 46, 48), active ? rgb565(235, 165, 255) : rgb565(90, 95, 100), 2);
  drawBarButton(g, mainBtnX(3), 92, "NEW",    "HAND", rgb565(20, 105, 150), rgb565(105, 220, 255), 2);
  drawBarButton(g, mainBtnX(4), 92, "BACK",   "",     rgb565(155, 38, 42),  rgb565(255, 125, 125), 2);
}

static void drawOtaOverlay(Arduino_GFX* g, const FaceState& st) {
  g->fillScreen(rgb565(12, 14, 18));
  g->fillRoundRect(34, 62, 412, 196, 14, rgb565(22, 24, 32));
  g->drawRoundRect(34, 62, 412, 196, 14, rgb565(65, 220, 145));
  g->drawRoundRect(35, 63, 410, 194, 13, rgb565(65, 220, 145));

  g->setTextSize(2);
  g->setTextColor(rgb565(95, 240, 165));
  g->setCursor(96, 84);
  g->print("UPDATING FIRMWARE...");

  char pctBuf[16];
  snprintf(pctBuf, sizeof(pctBuf), "%d%%", constrain(st.otaPercent, 0, 100));
  g->setTextSize(4);
  g->setTextColor(RGB565_WHITE);
  int pw = (int)strlen(pctBuf) * 24;
  g->setCursor(240 - pw / 2, 120);
  g->print(pctBuf);

  int bx = 64, by = 172, bw = 352, bh = 24;
  g->fillRoundRect(bx, by, bw, bh, 8, rgb565(36, 40, 48));
  int fw = (int)((bw - 4) * constrain(st.otaPercent, 0, 100) / 100.0f);
  if (fw > 4) g->fillRoundRect(bx + 2, by + 2, fw, bh - 4, 6, rgb565(50, 215, 130));
  g->drawRoundRect(bx, by, bw, bh, 8, rgb565(130, 190, 160));

  String msg = st.otaStatus.length() ? st.otaStatus : "Flashing over Wi-Fi...";
  g->setTextSize(1);
  g->setTextColor(rgb565(255, 215, 110));
  int mw = msg.length() * 6;
  g->setCursor(max(44, 240 - mw / 2), 216);
  g->print(msg);
}


// ===========================================================================
// v1.5 Chill Solo Mode & Hothead-vs-Chill Fight Mode
// ===========================================================================
static void blitSpriteAsset(Arduino_Canvas* g, const SpriteAsset& sp, int dstX, int dstY, int clipTop, int clipBottom) {
  if (!sp.buf || sp.w == 0 || sp.h == 0) return;
  uint16_t* fb = g->getFramebuffer();
  int yStart = max(0, clipTop - dstY);
  int yEnd   = min((int)sp.h, clipBottom - dstY);
  int xStart = max(0, -dstX);
  int xEnd   = min((int)sp.w, SCREEN_W - dstX);
  for (int y = yStart; y < yEnd; y++) {
    const uint16_t* srcRow = sp.buf + (size_t)y * sp.w;
    uint16_t* dstRow = fb + (size_t)(dstY + y) * SCREEN_W + dstX;
    for (int x = xStart; x < xEnd; x++) {
      uint16_t p = srcRow[x];
      if (p != 0) dstRow[x] = p;
    }
  }
}

static void drawSmokeWisps(Arduino_GFX* g, int baseX, int baseY, float tSec, float amp) {
  for (int k = 0; k < 3; k++) {
    int ox = baseX + (k - 1) * 14;
    float phase = tSec * 1.9f + k * 2.1f;
    int prevX = ox, prevY = baseY;
    for (int i = 1; i <= 14; i++) {
      int nx = ox + (int)(sinf(phase + i * 0.45f) * (5.0f + i * 0.35f) * amp);
      int ny = baseY - i * 6;
      uint8_t br = (uint8_t)max(30, 175 - i * 10);
      uint16_t col = rgb565(br, (uint8_t)min(255, br + 12), br);
      g->drawLine(prevX, prevY, nx, ny, col);
      if (i < 8) g->drawLine(prevX + 1, prevY, nx + 1, ny, col);
      prevX = nx; prevY = ny;
    }
  }
}

static void drawChillFallback(Arduino_GFX* g, int cx, int cy, float mouth) {
  g->fillCircle(cx, cy - 10, 52, rgb565(130, 86, 40));
  g->fillRoundRect(cx - 34, cy - 26, 68, 72, 24, rgb565(232, 186, 134));
  g->fillRoundRect(cx - 46, cy + 54, 92, 46, 14, rgb565(82, 98, 52));
  g->fillCircle(cx - 14, cy - 4, 9, RGB565_WHITE);
  g->fillCircle(cx + 14, cy - 4, 9, RGB565_WHITE);
  g->fillCircle(cx - 14, cy - 3, 4, RGB565_BLACK);
  g->fillCircle(cx + 14, cy - 3, 4, RGB565_BLACK);
  g->fillRect(cx - 24, cy - 14, 20, 9, rgb565(232, 186, 134));
  g->fillRect(cx + 4,  cy - 14, 20, 9, rgb565(232, 186, 134));
  g->drawFastHLine(cx - 23, cy - 5, 18, RGB565_BLACK);
  g->drawFastHLine(cx + 5,  cy - 5, 18, RGB565_BLACK);
  int mh = 4 + (int)(mouth * 16.0f);
  if (mouth > 0.12f) {
    g->fillRoundRect(cx - 16, cy + 16, 32, mh, 6, rgb565(90, 25, 30));
    g->drawRoundRect(cx - 16, cy + 16, 32, mh, 6, RGB565_BLACK);
  } else {
    g->drawLine(cx - 14, cy + 20, cx + 14, cy + 18, RGB565_BLACK);
    g->drawLine(cx - 14, cy + 21, cx + 14, cy + 19, RGB565_BLACK);
  }
}

static void drawSoloTopPills(Arduino_Canvas* g, const FaceState& st); // v1.6.5 forward decl

static void drawChillScreen(Arduino_Canvas* g, const FaceState& st) {
  uint32_t now = millis();
  float tSec = now * 0.001f;

  for (int y = 0; y < SCREEN_H; y += 4) {
    float f = (float)y / (float)SCREEN_H;
    uint16_t col = lerpColor(10, 26, 20, 22, 12, 34, f);
    g->fillRect(0, y, SCREEN_W, 4, col);
  }

  int pulse = (int)(sinf(tSec * 2.2f) * 6.0f);
  g->fillCircle(240, 138, 102 + pulse, rgb565(22, 46, 36));
  g->fillCircle(240, 138, 72 + pulse / 2, rgb565(34, 58, 52));

  g->fillRect(0, 0, SCREEN_W, 38, rgb565(12, 22, 18));
  g->drawFastHLine(0, 38, SCREEN_W, rgb565(50, 110, 74));

  g->setTextSize(2);
  g->setTextColor(rgb565(120, 235, 150));
  g->setCursor(6, 11);
  g->print("CHILL");

  int bx = 72, by = 10, bw = 82, bh = 18;
  g->fillRoundRect(bx, by, bw, bh, 6, rgb565(26, 32, 36));
  int fillW = (int)((bw - 4) * constrain(st.chill / 100.0f, 0.0f, 1.0f));
  if (fillW > 2) g->fillRoundRect(bx + 2, by + 2, fillW, bh - 4, 4, rgb565(90, 215, 130));
  g->drawRoundRect(bx, by, bw, bh, 6, rgb565(90, 145, 110));

  g->setTextSize(1);
  g->setTextColor(rgb565(190, 160, 245));
  g->setCursor(159, 15);
  g->print(st.chill >= 70.0f ? "ZEN" : "CHILL");

  drawSoloTopPills(g, st);

  drawSmokeWisps(g, 316, 176, tSec, 1.05f);
  drawSmokeWisps(g, 164, 184, tSec + 1.4f, 0.85f);

  int bobY = (int)(sinf(tSec * 1.8f) * 2.5f) - (int)(st.mouthLevel * 4.0f);
  bool prankOn = prankActive(st, now);
  int shakeX = (prankOn && st.prank == PRANK_HORN) ? (int)(sinf(tSec * 45.0f) * 4.0f) : 0;

  const SpriteAsset& sp = chillSoloSprite();
  if (sp.buf) {
    int sx = 240 - sp.w / 2 + shakeX;
    int sy = 40 + bobY;
    blitSpriteAsset(g, sp, sx, sy, 39, 236);
    if (st.mouthLevel > 0.10f) {
      int mw = 14 + (int)(st.mouthLevel * 22.0f);
      int mh = 3 + (int)(st.mouthLevel * 6.0f);
      g->fillRoundRect(240 - mw / 2 + shakeX, sy + 94, mw, mh, 3, rgb565(70, 24, 24));
    }
  } else {
    drawChillFallback(g, 240 + shakeX, 136 + bobY, st.mouthLevel);
  }

  drawPrankFxCenter(g, st, now);

  if (st.recording) {
    uint8_t bars[32];
    audioGetMicBars(bars);
    g->fillRoundRect(48, 198, 384, 50, 10, rgb565(18, 28, 24));
    g->drawRoundRect(48, 198, 384, 50, 10, rgb565(110, 235, 150));
    for (int i = 0; i < 32; i++) {
      int h = max(3, (int)bars[i] * 28 / 100);
      g->fillRect(58 + i * 11, 240 - h, 8, h, rgb565(90, 225, 145));
    }
  } else {
    String cap = (now < st.bannerUntilMs && st.bannerText.length() > 0)
                   ? st.bannerText
                   : (st.chillReady ? String("EASY, MAN... WE'RE ALL GOOD.") : String("INSERT SD CARD FOR CHILL GUY PACK"));
    if (cap.length() > 46) cap = cap.substring(0, 46);
    g->fillRoundRect(24, 228, 432, 24, 8, rgb565(20, 20, 32));
    g->drawRoundRect(24, 228, 432, 24, 8, rgb565(110, 210, 140));
    g->setTextSize(1);
    g->setTextColor(rgb565(225, 245, 225));
    int tw = cap.length() * 6;
    g->setCursor(240 - tw / 2, 236);
    g->print(cap);
  }

  g->fillRect(0, 258, SCREEN_W, 62, rgb565(14, 18, 18));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(50, 110, 74));

  if (st.prankBarOpen) {
    struct PBtn { const char* l1; const char* l2; uint16_t bg; uint16_t border; };
    PBtn pb[6] = {
      { "WATER",  "MIST",   rgb565(10, 120, 200),  rgb565(120, 220, 255) },
      { "HORN",   "LOUD",   rgb565(225, 80, 20),   rgb565(255, 180, 90) },
      { "WRENCH", "BONK",   rgb565(120, 128, 140), rgb565(225, 230, 240) },
      { "SPLAT",  "SAUCE",  rgb565(150, 30, 40),   rgb565(170, 160, 60) },
      { "HAIR",   "BOOP",   rgb565(80, 130, 55),   rgb565(165, 230, 120) },
      { "BACK",   "",       rgb565(70, 68, 76),    rgb565(160, 158, 170) }
    };
    for (int i = 0; i < 6; i++) drawBarButton(g, prankBtnX(i), 76, pb[i].l1, pb[i].l2, pb[i].bg, pb[i].border, 2);
  } else {
    struct BtnDef { const char* l1; const char* l2; uint16_t bg; uint16_t border; };
    BtnDef btns[5] = {
      { "CHILL",   "LINE",    rgb565(38, 118, 72),  rgb565(110, 230, 145) },
      { "MUNCH",   "SNACKS",  rgb565(120, 82, 34),  rgb565(230, 175, 85) },
      { "PRANKS",  "MESS UP", rgb565(100, 46, 155), rgb565(185, 135, 235) },
      { st.recording ? "SPEAK" : "HECKLE",
        st.recording ? "NOW!!" : "BACK",
        st.recording ? rgb565(225, 20, 35) : rgb565(24, 102, 112),
        st.recording ? rgb565(255, 210, 90) : rgb565(90, 210, 215) },
      { "SETUP",   "& VOL",   rgb565(50, 54, 66),   rgb565(135, 140, 160) }
    };
    for (int i = 0; i < 5; i++) drawBarButton(g, mainBtnX(i), 92, btns[i].l1, btns[i].l2, btns[i].bg, btns[i].border, 2);
  }
}

static void drawScaledHotheadFight(Arduino_Canvas* g, int cx, int topY, float scale, float mouth, bool angryTalk, float tSec) {
  if (!s_spriteBuf || s_spriteW == 0 || s_spriteH == 0) return;
  int dw = (int)(s_spriteW * scale);
  int dh = (int)(s_spriteH * scale);
  int dstX = cx - (int)(62 * scale);
  uint16_t* fb = g->getFramebuffer();
  for (int dy = 0; dy < dh; dy++) {
    int py = topY + dy;
    if (py < 40 || py >= 226) continue;
    int sy = (int)(dy / scale);
    if (sy >= (int)s_spriteH) sy = s_spriteH - 1;
    const uint16_t* srcRow = s_spriteBuf + (size_t)sy * s_spriteW;
    uint16_t* dstRow = fb + (size_t)py * SCREEN_W;
    for (int dx = 0; dx < dw; dx++) {
      int px = dstX + dx;
      if (px < 0 || px >= SCREEN_W) continue;
      int sx = (int)(dx / scale);
      if (sx >= (int)s_spriteW) sx = s_spriteW - 1;
      uint16_t p = srcRow[sx];
      if (p != 0) dstRow[px] = p;
    }
  }
  int eyeY = topY + (int)(122 * scale);
  int lx = cx - (int)(18 * scale), rx = cx + (int)(18 * scale);
  int er = (int)(13 * scale);
  g->fillCircle(lx, eyeY, er, RGB565_WHITE); g->drawCircle(lx, eyeY, er, RGB565_BLACK);
  g->fillCircle(rx, eyeY, er, RGB565_WHITE); g->drawCircle(rx, eyeY, er, RGB565_BLACK);
  g->fillCircle(lx + 3, eyeY, er / 2, RGB565_BLACK);
  g->fillCircle(rx + 3, eyeY, er / 2, RGB565_BLACK);
  for (int k = 0; k < 4; k++) {
    g->drawLine(lx - er, eyeY - er - 4 + k, lx + er - 2, eyeY - er + 4 + k, RGB565_BLACK);
    g->drawLine(rx - er + 2, eyeY - er + 4 + k, rx + er, eyeY - er - 4 + k, RGB565_BLACK);
  }
  int my = topY + (int)(152 * scale);
  int mh = angryTalk ? (10 + (int)(mouth * 20.0f)) : 10;
  int mw = (int)(44 * scale);
  g->fillRoundRect(cx - mw / 2, my, mw, mh, 5, rgb565(95, 14, 20));
  g->drawRoundRect(cx - mw / 2, my, mw, mh, 5, RGB565_BLACK);
  g->fillRect(cx - mw / 2 + 4, my + 2, mw - 8, 4, RGB565_WHITE);
  if (angryTalk) {
    int ty = topY + 6;
    uint16_t arcCol = rgb565(90, 215, 255);
    int j1 = (int)(sinf(tSec * 40.0f) * 5.0f);
    g->drawLine(cx - 52, ty + j1, cx - 18, ty - j1, arcCol);
    g->drawLine(cx - 18, ty - j1, cx + 18, ty + j1, arcCol);
    g->drawLine(cx + 18, ty + j1, cx + 52, ty - j1, arcCol);
    g->fillCircle(cx, ty, 4, RGB565_WHITE);
  }
  int pOff = (int)(fmodf(tSec * 22.0f, 18.0f));
  g->fillCircle(cx - 56, topY + 78 - pOff, 8, rgb565(205, 205, 215));
  g->fillCircle(cx + 58, topY + 72 - pOff, 7, rgb565(190, 190, 205));
}

static uint16_t charPrimaryColor(uint8_t ch) {
  switch (ch) {
    case CHAR_HOTHEAD: return rgb565(255, 110, 65);
    case CHAR_CHILL:  return rgb565(120, 235, 150);
    case CHAR_HIPSTER:     return rgb565(95, 220, 245);
    case CHAR_GRUMPY:    return rgb565(255, 105, 95);
    default:           return RGB565_WHITE;
  }
}

static uint16_t charGlowColor(uint8_t ch, bool active) {
  switch (ch) {
    case CHAR_HOTHEAD: return active ? rgb565(95, 20, 12)  : rgb565(48, 14, 12);
    case CHAR_CHILL:  return active ? rgb565(20, 74, 46)  : rgb565(16, 38, 28);
    case CHAR_HIPSTER:     return active ? rgb565(14, 72, 100) : rgb565(10, 36, 52);
    case CHAR_GRUMPY:    return active ? rgb565(110, 18, 24) : rgb565(52, 12, 18);
    default:           return rgb565(30, 30, 40);
  }
}

static void drawPrankFxCenter(Arduino_Canvas* g, const FaceState& st, uint32_t now) {
  if (!prankActive(st, now)) return;
  float pt = prankElapsed(st, now);
  switch (st.prank) {
    case PRANK_WATER:  drawPrankWater(g, st, pt, 173, 18, 240); break;
    case PRANK_HORN:   drawPrankHorn(g, pt, 173, 12, 240); break;
    case PRANK_WRENCH: drawPrankWrench(g, pt, 173, 52); break;
    case PRANK_SPLAT:  drawPrankSplat(g, st, pt, 240, 26); break;
    case PRANK_CAP: {
      float r = 18.0f + fmodf(pt * 26.0f, 22.0f);
      drawStarShape(g, 240, 56, r, pt * 4.0f, rgb565(255, 225, 70), rgb565(210, 90, 15));
      break;
    }
    default: break;
  }
}

// v1.6.5 Clean top bar for Chill / Hipster / GRUMPY: big ROSTER + FIGHT pills, WIFI / BAT status
static void drawSoloTopPills(Arduino_Canvas* g, const FaceState& st) {
  g->fillRoundRect(194, 5, 77, 28, 6, rgb565(50, 72, 128));
  g->drawRoundRect(194, 5, 77, 28, 6, rgb565(140, 185, 250));
  g->setTextColor(RGB565_WHITE);
  g->setTextSize(2);
  g->setCursor(194 + (77 - 6 * 12) / 2, 11);
  g->print("ROSTER");

  g->fillRoundRect(278, 5, 79, 28, 6, rgb565(165, 42, 22));
  g->drawRoundRect(278, 5, 79, 28, 6, rgb565(255, 205, 70));
  g->drawRoundRect(279, 6, 77, 26, 5, rgb565(255, 205, 70));
  g->setTextColor(rgb565(255, 225, 120));
  g->setCursor(278 + (79 - 5 * 12) / 2, 11);
  g->print("FIGHT");

  g->setTextSize(1);
  g->setTextColor(RGB565_WHITE);
  uint16_t wfBg = st.wifiConnected ? rgb565(18, 92, 128) : (st.apActive ? rgb565(140, 96, 15) : rgb565(55, 45, 50));
  g->fillRoundRect(364, 8, 50, 22, 5, wfBg);
  g->setCursor(364 + (st.apActive ? 16 : 13), 15);
  g->print(st.apActive ? "AP!" : "WIFI");

  uint16_t batBg = st.usbPlugged ? rgb565(20, 95, 52) : rgb565(45, 38, 44);
  g->fillRoundRect(420, 8, 54, 22, 5, batBg);
  g->drawRoundRect(420, 8, 54, 22, 5, st.usbPlugged ? rgb565(80, 245, 130) : rgb565(95, 85, 95));
  g->setCursor(431, 15);
  if (st.batteryPct >= 0) g->printf("%d%%", st.batteryPct);
  else g->print("USB");
}

static void drawHipsterScreen(Arduino_Canvas* g, const FaceState& st) {
  uint32_t now = millis();
  float tSec = now * 0.001f;

  g->fillScreen(rgb565(7, 24, 40));
  int glowR = 92 + (int)(sinf(tSec * 2.1f) * 6.0f);
  g->fillCircle(240, 138, glowR, rgb565(12, 58, 78));
  g->fillCircle(240, 138, glowR - 26, rgb565(16, 78, 92));

  g->fillRect(0, 0, SCREEN_W, 38, rgb565(8, 20, 34));
  g->drawFastHLine(0, 38, SCREEN_W, rgb565(45, 130, 165));

  g->setTextSize(1);
  g->setTextColor(rgb565(105, 225, 245));
  g->setCursor(8, 15);
  g->print("SNARK");

  int bx = 42, by = 11, bw = 110, bh = 16;
  g->fillRoundRect(bx, by, bw, bh, 6, rgb565(16, 30, 44));
  int fillW = (int)((bw - 4) * constrain(st.snark / 100.0f, 0.0f, 1.0f));
  if (fillW > 2) g->fillRoundRect(bx + 2, by + 2, fillW, bh - 4, 4, rgb565(55, 205, 225));
  g->drawRoundRect(bx, by, bw, bh, 6, rgb565(75, 135, 160));

  g->setTextColor(rgb565(150, 235, 200));
  g->setCursor(158, 15);
  g->print("FACT");

  drawSoloTopPills(g, st);

  int bobY = (int)(sinf(tSec * 2.0f) * 2.0f) - (int)(st.mouthLevel * 4.0f);
  bool prankOn = prankActive(st, now);
  int shakeX = (prankOn && st.prank == PRANK_HORN) ? (int)(sinf(tSec * 45.0f) * 4.0f) : 0;

  const SpriteAsset& sp = hipsterSoloSprite();
  if (sp.buf) {
    int sx = 240 - sp.w / 2 + shakeX;
    int sy = 40 + bobY;
    blitSpriteAsset(g, sp, sx, sy, 39, 236);
    if (st.mouthLevel > 0.10f) {
      int mw = 14 + (int)(st.mouthLevel * 20.0f);
      int mh = 3 + (int)(st.mouthLevel * 6.0f);
      g->fillRoundRect(240 - mw / 2 + shakeX, sy + 92, mw, mh, 3, rgb565(75, 26, 26));
    }
  } else {
    g->fillCircle(240, 128, 42, rgb565(228, 185, 145));
    g->drawCircle(224, 120, 12, RGB565_BLACK);
    g->drawCircle(256, 120, 12, RGB565_BLACK);
  }

  drawPrankFxCenter(g, st, now);

  String cap = (now < st.bannerUntilMs && st.bannerText.length() > 0)
                 ? st.bannerText
                 : (st.hipsterReady ? String("ACTUALLY, THE DATA SAYS OTHERWISE.") : String("INSERT SD CARD FOR HIPSTER PACK"));
  if (cap.length() > 48) cap = cap.substring(0, 48);
  g->fillRoundRect(20, 228, 440, 24, 8, rgb565(12, 26, 40));
  g->drawRoundRect(20, 228, 440, 24, 8, rgb565(80, 200, 225));
  g->setTextSize(1);
  g->setTextColor(rgb565(215, 245, 255));
  g->setCursor(240 - (int)cap.length() * 3, 236);
  g->print(cap);

  g->fillRect(0, 258, SCREEN_W, 62, rgb565(10, 18, 28));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(45, 130, 165));

  if (st.prankBarOpen) {
    struct PBtn { const char* l1; const char* l2; uint16_t bg; uint16_t border; };
    PBtn pb[6] = {
      { "WATER",  "SPLASH", rgb565(10, 120, 200),  rgb565(120, 220, 255) },
      { "HORN",   "LOUD",   rgb565(225, 80, 20),   rgb565(255, 180, 90) },
      { "WRENCH", "BONK",   rgb565(120, 128, 140), rgb565(225, 230, 240) },
      { "SPLAT",  "SAUCE",  rgb565(150, 30, 40),   rgb565(170, 160, 60) },
      { "BUN",    "BOOP",   rgb565(20, 110, 120),  rgb565(110, 225, 230) },
      { "BACK",   "",       rgb565(65, 58, 72),    rgb565(160, 150, 175) }
    };
    for (int i = 0; i < 6; i++) {
      drawBarButton(g, prankBtnX(i), 76, pb[i].l1, pb[i].l2, pb[i].bg, pb[i].border, 1);
    }
  } else {
    drawBarButton(g, mainBtnX(0), 91, "HOT",   "TAKE",  rgb565(20, 92, 134),  rgb565(85, 195, 245), 2);
    drawBarButton(g, mainBtnX(1), 91, "FACT",  "CHECK", rgb565(18, 112, 110), rgb565(80, 215, 205), 2);
    drawBarButton(g, mainBtnX(2), 91, "PRANKS","",      rgb565(100, 48, 150), rgb565(185, 135, 235), 2);
    drawBarButton(g, mainBtnX(3), 91, "ROSTER","",      rgb565(42, 70, 122),  rgb565(125, 165, 235), 2);
    drawBarButton(g, mainBtnX(4), 91, "SETUP", "",      rgb565(56, 54, 68),   rgb565(145, 142, 165), 2);
  }
}

static void drawGrumpyScreen(Arduino_Canvas* g, const FaceState& st) {
  uint32_t now = millis();
  float tSec = now * 0.001f;

  g->fillScreen(rgb565(30, 10, 16));
  int glowR = 94 + (int)(sinf(tSec * 2.4f) * 6.0f);
  g->fillCircle(240, 138, glowR, rgb565(92, 18, 22));
  g->fillCircle(240, 138, glowR - 28, rgb565(128, 34, 24));

  // Decorative gold stars
  const int sx[6] = { 54, 424, 38, 442, 88, 396 };
  const int sy[6] = { 66, 74, 154, 168, 202, 208 };
  for (int i = 0; i < 6; i++) {
    g->fillCircle(sx[i], sy[i], 3, rgb565(240, 205, 95));
    g->drawFastHLine(sx[i] - 5, sy[i], 11, rgb565(240, 205, 95));
    g->drawFastVLine(sx[i], sy[i] - 5, 11, rgb565(240, 205, 95));
  }

  g->fillRect(0, 0, SCREEN_W, 38, rgb565(28, 10, 16));
  g->drawFastHLine(0, 38, SCREEN_W, rgb565(180, 65, 55));

  g->setTextSize(1);
  g->setTextColor(rgb565(255, 120, 100));
  g->setCursor(6, 15);
  g->print("GRUMP");

  int bx = 54, by = 11, bw = 96, bh = 16;
  g->fillRoundRect(bx, by, bw, bh, 6, rgb565(42, 18, 24));
  int fillW = (int)((bw - 4) * constrain(st.grumpMeter / 100.0f, 0.0f, 1.0f));
  if (fillW > 2) g->fillRoundRect(bx + 2, by + 2, fillW, bh - 4, 4, rgb565(232, 58, 48));
  g->drawRoundRect(bx, by, bw, bh, 6, rgb565(160, 82, 82));

  g->setTextColor(rgb565(250, 212, 90));
  g->setCursor(156, 15);
  g->print("HYPE");

  drawSoloTopPills(g, st);

  int bobY = (int)(sinf(tSec * 2.1f) * 2.0f) - (int)(st.mouthLevel * 4.0f);
  bool prankOn = prankActive(st, now);
  int shakeX = (prankOn && st.prank == PRANK_HORN) ? (int)(sinf(tSec * 45.0f) * 4.0f) : 0;

  const SpriteAsset& sp = grumpySoloSprite();
  if (sp.buf) {
    int sx0 = 240 - sp.w / 2 + shakeX;
    int sy0 = 40 + bobY;
    blitSpriteAsset(g, sp, sx0, sy0, 39, 236);
    if (st.mouthLevel > 0.10f) {
      int mw = 22 + (int)(st.mouthLevel * 14.0f);
      int mh = 5 + (int)(st.mouthLevel * 8.0f);
      int mx = 240 - mw / 2 + shakeX;
      int my = sy0 + 87;
      g->fillRoundRect(mx, my, mw, mh, 4, rgb565(58, 16, 18));
      g->fillRect(mx + 3, my + 1, mw - 6, 2, rgb565(245, 242, 238));
      if (mh >= 9) {
        g->fillRoundRect(mx + mw / 4, my + mh - 3, mw / 2, 2, 1, rgb565(205, 88, 96));
      }
      g->drawRoundRect(mx, my, mw, mh, 4, rgb565(24, 14, 14));
    }
  } else {
    g->fillCircle(240, 128, 42, rgb565(232, 184, 142));
    g->fillRoundRect(202, 74, 76, 30, 8, rgb565(205, 30, 30));
  }

  drawPrankFxCenter(g, st, now);

  String cap = (now < st.bannerUntilMs && st.bannerText.length() > 0)
                 ? st.bannerText
                 : (st.grumpyReady ? String("HUMPH! KIDS THESE DAYS...") : String("INSERT SD CARD FOR GRUMPY PACK"));
  if (cap.length() > 48) cap = cap.substring(0, 48);
  g->fillRoundRect(20, 228, 440, 24, 8, rgb565(28, 14, 22));
  g->drawRoundRect(20, 228, 440, 24, 8, rgb565(240, 192, 72));
  g->setTextSize(1);
  g->setTextColor(rgb565(255, 238, 185));
  g->setCursor(240 - (int)cap.length() * 3, 236);
  g->print(cap);

  g->fillRect(0, 258, SCREEN_W, 62, rgb565(18, 12, 22));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(180, 65, 55));

  if (st.prankBarOpen) {
    struct PBtn { const char* l1; const char* l2; uint16_t bg; uint16_t border; };
    PBtn pb[6] = {
      { "WATER",  "SPLASH", rgb565(10, 120, 200),  rgb565(120, 220, 255) },
      { "HORN",   "LOUD",   rgb565(225, 80, 20),   rgb565(255, 180, 90) },
      { "WRENCH", "BONK",   rgb565(120, 128, 140), rgb565(225, 230, 240) },
      { "SPLAT",  "SAUCE",  rgb565(150, 30, 40),   rgb565(170, 160, 60) },
      { "CAP",    "FLIP",   rgb565(190, 35, 35),   rgb565(255, 200, 90) },
      { "BACK",   "",       rgb565(65, 58, 72),    rgb565(160, 150, 175) }
    };
    for (int i = 0; i < 6; i++) {
      drawBarButton(g, prankBtnX(i), 76, pb[i].l1, pb[i].l2, pb[i].bg, pb[i].border, 1);
    }
  } else {
    drawBarButton(g, mainBtnX(0), 91, "RANT",    "", rgb565(162, 32, 32),  rgb565(250, 105, 85),  2);
    drawBarButton(g, mainBtnX(1), 91, "GROUCH", "", rgb565(30, 44, 124),  rgb565(120, 145, 245), 1);
    drawBarButton(g, mainBtnX(2), 91, "PRANKS",  "", rgb565(100, 48, 150), rgb565(185, 135, 235), 2);
    drawBarButton(g, mainBtnX(3), 91, "ROSTER",  "", rgb565(132, 92, 22),  rgb565(245, 202, 82),  2);
    drawBarButton(g, mainBtnX(4), 91, "SETUP",   "", rgb565(56, 54, 68),   rgb565(145, 142, 165), 2);
  }
}

static void drawRosterScreen(Arduino_Canvas* g, const FaceState& st) {
  g->fillScreen(rgb565(12, 14, 22));
  g->fillRect(0, 0, SCREEN_W, 42, rgb565(20, 22, 34));
  g->drawFastHLine(0, 42, SCREEN_W, rgb565(90, 110, 165));

  g->setTextSize(2);
  g->setTextColor(rgb565(255, 220, 90));
  g->setCursor(12, 6);
  g->print("FIGHT ROSTER");

  g->setTextSize(1);
  g->setTextColor(rgb565(190, 215, 245));
  g->setCursor(12, 27);
  if (st.rosterPickMode == 0) {
    g->print("TAP ANY CHARACTER FOR SOLO MODE");
  } else if (st.rosterPickMode == 1) {
    g->print("FIGHT MODE: TAP FIGHTER 1");
  } else {
    g->printf("FIGHT MODE: %s VS ... TAP FIGHTER 2", rosterCharName((RosterChar)st.rosterFirstFighter));
  }

  g->setTextColor(rgb565(140, 220, 160));
  g->setCursor(338, 16);
  g->printf("%d FIGHTS READY", rosterTotalFightCount());

  struct RCard {
    uint8_t ch;
    const char* name;
    const char* sub;
    uint16_t bg;
    uint16_t bd;
    bool ready;
  };
  RCard cards[4] = {
    { CHAR_HOTHEAD, "HOTHEAD", "DESK PET MASCOT",  rgb565(82, 22, 18),  rgb565(255, 110, 65),  true },
    { CHAR_CHILL,  "CHILL GUY",  "LAID-BACK ZEN",  rgb565(18, 66, 42),  rgb565(115, 235, 150), st.chillReady },
    { CHAR_HIPSTER,     "HIPSTER",     "MATCHA & DATA",  rgb565(14, 54, 78),  rgb565(85, 215, 245),  st.hipsterReady },
    { CHAR_GRUMPY,    "GRUMPY",    "SHORT-FUSED GRUMP",rgb565(78, 18, 30),  rgb565(250, 195, 75),  st.grumpyReady }
  };

  for (int i = 0; i < 4; i++) {
    int col = i % 2;
    int row = i / 2;
    int x = 14 + col * 230;
    int y = 52 + row * 98;
    int w = 222, h = 88;
    bool picked1 = (st.rosterPickMode == 2 && st.rosterFirstFighter == cards[i].ch);
    g->fillRoundRect(x, y, w, h, 10, cards[i].bg);
    g->drawRoundRect(x, y, w, h, 10, picked1 ? rgb565(255, 235, 80) : cards[i].bd);
    if (picked1) g->drawRoundRect(x + 1, y + 1, w - 2, h - 2, 9, RGB565_WHITE);

    g->setTextSize(2);
    g->setTextColor(RGB565_WHITE);
    g->setCursor(x + 14, y + 14);
    g->print(cards[i].name);

    g->setTextSize(1);
    g->setTextColor(cards[i].bd);
    g->setCursor(x + 14, y + 40);
    g->print(cards[i].sub);

    g->setTextColor(cards[i].ready ? rgb565(190, 245, 200) : rgb565(210, 130, 130));
    g->setCursor(x + 14, y + 60);
    if (picked1) g->print("FIGHTER 1 SELECTED!");
    else if (cards[i].ch == CHAR_HOTHEAD) g->print("BUILT-IN + SD PACK");
    else if (cards[i].ch == CHAR_CHILL)  g->printf("%d CLIPS ON SD", chillTotalClips());
    else if (cards[i].ch == CHAR_HIPSTER)     g->printf("%d CLIPS ON SD", hipsterTotalClips());
    else                                  g->printf("%d CLIPS ON SD", grumpyTotalClips());
  }

  g->fillRect(0, 258, SCREEN_W, 62, rgb565(16, 16, 24));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(80, 90, 130));
  drawBarButton(g, 8,   150, "SOLO",  "MODE",
                st.rosterPickMode == 0 ? rgb565(28, 122, 84) : rgb565(42, 48, 60),
                st.rosterPickMode == 0 ? rgb565(115, 245, 165) : rgb565(120, 130, 150), 2);
  drawBarButton(g, 165, 150, "FIGHT", "PICK 2",
                st.rosterPickMode > 0 ? rgb565(168, 46, 28) : rgb565(56, 36, 40),
                st.rosterPickMode > 0 ? rgb565(255, 205, 75) : rgb565(150, 110, 110), 2);
  drawBarButton(g, 322, 150, "BACK",  "",
                rgb565(56, 54, 68), rgb565(145, 142, 165), 2);
}

static void drawFighterSlot(Arduino_Canvas* g, uint8_t ch, int cx, bool speaking, float mouth, float tSec) {
  if (ch == CHAR_HOTHEAD) {
    int shake = speaking ? (int)(sinf(tSec * 48.0f) * 3.0f) : 0;
    drawScaledHotheadFight(g, cx + shake, 46, 0.80f, speaking ? mouth : 0.0f, speaking, tSec);
    return;
  }
  int bob = (int)(sinf(tSec * 1.9f) * 2.0f) - (speaking ? (int)(mouth * 3.5f) : 0);
  const SpriteAsset* sp = nullptr;
  int mouthOffY = 86;
  if (ch == CHAR_CHILL) {
    drawSmokeWisps(g, cx + 62, 168, tSec, 0.9f);
    sp = &chillFightSprite();
    mouthOffY = 86;
  } else if (ch == CHAR_HIPSTER) {
    sp = &hipsterFightSprite();
    mouthOffY = 84;
  } else if (ch == CHAR_GRUMPY) {
    sp = &grumpyFightSprite();
    mouthOffY = 81;
  }
  if (sp && sp->buf) {
    int sx = cx - sp->w / 2;
    int sy = 42 + bob;
    blitSpriteAsset(g, *sp, sx, sy, 40, 224);
    if (speaking && mouth > 0.10f) {
      if (ch == CHAR_GRUMPY) {
        int mw = 20 + (int)(mouth * 12.0f);
        int mh = 5 + (int)(mouth * 7.0f);
        int mx = cx - mw / 2;
        int my = sy + mouthOffY;
        g->fillRoundRect(mx, my, mw, mh, 3, rgb565(58, 16, 18));
        g->fillRect(mx + 3, my + 1, mw - 6, 2, rgb565(245, 242, 238));
        if (mh >= 8) {
          g->fillRoundRect(mx + mw / 4, my + mh - 3, mw / 2, 2, 1, rgb565(205, 88, 96));
        }
        g->drawRoundRect(mx, my, mw, mh, 3, rgb565(24, 14, 14));
      } else {
        int mw = 12 + (int)(mouth * 18.0f);
        int mh = 3 + (int)(mouth * 5.0f);
        g->fillRoundRect(cx - mw / 2, sy + mouthOffY, mw, mh, 3, rgb565(70, 24, 24));
      }
    }
  } else {
    drawChillFallback(g, cx, 134 + bob, speaking ? mouth : 0.0f);
  }
}

static void drawFightHpBar(Arduino_Canvas* g, int x, int y, int w, int h, uint8_t hp, bool fromRight) {
  hp = (hp > 100) ? 100 : hp;
  g->fillRoundRect(x, y, w, h, 3, rgb565(28, 22, 30));
  uint16_t col = (hp > 50) ? rgb565(60, 210, 80) : ((hp >= 25) ? rgb565(245, 205, 50) : rgb565(230, 45, 40));
  int fw = (w - 4) * hp / 100;
  if (fw > 0) {
    int fx = fromRight ? (x + w - 2 - fw) : (x + 2);
    g->fillRect(fx, y + 2, fw, h - 4, col);
  }
  g->drawRoundRect(x, y, w, h, 3, rgb565(210, 200, 190));
  g->drawRoundRect(x - 1, y - 1, w + 2, h + 2, 4, rgb565(8, 6, 10));
}

static const uint32_t kSmackFxMsRender = 800; // v1.6.6 (matches kSmackFxMs in main.cpp)

static void drawFightScreen(Arduino_Canvas* g, const FaceState& st) {
  uint32_t now = millis();
  float tSec = now * 0.001f;
  uint8_t leftCh  = (st.fightLeft  < CHAR_COUNT) ? st.fightLeft  : CHAR_HOTHEAD;
  uint8_t rightCh = (st.fightRight < CHAR_COUNT) ? st.fightRight : CHAR_CHILL;
  if (leftCh == rightCh) rightCh = (leftCh + 1) % CHAR_COUNT;

  uint16_t lCol = charPrimaryColor(leftCh);
  uint16_t rCol = charPrimaryColor(rightCh);
  const uint16_t kGold = rgb565(255, 205, 60);
  bool ko = (st.fightWinner == 1 || st.fightWinner == 2);
  bool hitActive = !ko && (st.fightHitSlot == 1 || st.fightHitSlot == 2) &&
                   ((int32_t)(now - st.fightHitUntilMs) < 0);
  bool lHit = hitActive && st.fightHitSlot == 1;
  bool rHit = hitActive && st.fightHitSlot == 2;
  int lShake = lHit ? (int)(sinf(tSec * 70.0f) * 6.0f) : 0;
  int rShake = rHit ? (int)(sinf(tSec * 70.0f) * 6.0f) : 0;

  g->fillScreen(rgb565(14, 13, 22));
  int lGlow = (st.fightSpeaker == 1) ? 88 + (int)(sinf(tSec * 12.0f) * 7.0f) : 68;
  int rGlow = (st.fightSpeaker == 2) ? 88 + (int)(sinf(tSec * 12.0f) * 7.0f) : 68;
  if (ko && st.fightWinner == 1) lGlow = 90 + (int)(sinf(tSec * 6.0f) * 5.0f);
  if (ko && st.fightWinner == 2) rGlow = 90 + (int)(sinf(tSec * 6.0f) * 5.0f);
  g->fillCircle(120 + lShake, 138, lGlow, charGlowColor(leftCh,  st.fightSpeaker == 1 || (ko && st.fightWinner == 1)));
  g->fillCircle(360 + rShake, 138, rGlow, charGlowColor(rightCh, st.fightSpeaker == 2 || (ko && st.fightWinner == 2)));

  // ---- Top bar: names, VS, round pill, Wi-Fi ----
  g->fillRect(0, 0, SCREEN_W, 38, rgb565(18, 14, 22));
  g->drawFastHLine(0, 38, SCREEN_W, rgb565(120, 80, 65));
  g->setTextSize(2);
  g->setTextColor(lCol);
  g->setCursor(8, 11);
  g->print(rosterCharName((RosterChar)leftCh));

  g->setTextColor(rgb565(255, 220, 80));
  g->setCursor(226, 11);
  g->print("VS");

  const char* rName = rosterCharName((RosterChar)rightCh);
  g->setTextColor(rCol);
  g->setCursor(472 - (int)strlen(rName) * 12, 11);
  g->print(rName);

  g->setTextSize(1);
  if (st.fightRoundTotal > 0) {
    uint8_t rnd = st.fightRound ? st.fightRound : 1;
    g->fillRoundRect(116, 9, 54, 20, 5, (rnd >= st.fightRoundTotal) ? rgb565(140, 30, 24) : rgb565(70, 36, 95));
    g->drawRoundRect(116, 9, 54, 20, 5, rgb565(255, 205, 90));
    g->setTextColor(RGB565_WHITE);
    g->setCursor(125, 15);
    g->printf("R%u/%u", rnd, st.fightRoundTotal);
  }
  uint16_t wfBg = st.wifiConnected ? rgb565(18, 92, 128) : rgb565(55, 45, 50);
  g->fillRoundRect(304, 9, 44, 20, 5, wfBg);
  g->setTextColor(RGB565_WHITE);
  g->setCursor(314, 15);
  g->print("WIFI");

  // ---- Arcade HP bars just under the top bar ----
  drawFightHpBar(g, 14,  42, 202, 11, st.fightHpLeft,  false);
  drawFightHpBar(g, 264, 42, 202, 11, st.fightHpRight, true);

  // ---- Speaker outline / hit flash / K.O. highlight ----
  if (!ko && st.fightSpeaker == 1) {
    g->drawRoundRect(14, 56, 212, 166, 10, lCol);
    g->drawRoundRect(15, 57, 210, 164, 9,  rgb565(255, 220, 120));
  } else if (!ko && st.fightSpeaker == 2) {
    g->drawRoundRect(254, 56, 212, 166, 10, rCol);
    g->drawRoundRect(255, 57, 210, 164, 9,  rgb565(255, 220, 120));
  }
  if (lHit) {
    g->drawRoundRect(14 + lShake, 56, 212, 166, 10, rgb565(255, 40, 30));
    g->drawRoundRect(15 + lShake, 57, 210, 164, 9,  rgb565(255, 110, 80));
    g->drawRoundRect(16 + lShake, 58, 208, 162, 8,  rgb565(200, 20, 20));
  }
  if (rHit) {
    g->drawRoundRect(254 + rShake, 56, 212, 166, 10, rgb565(255, 40, 30));
    g->drawRoundRect(255 + rShake, 57, 210, 164, 9,  rgb565(255, 110, 80));
    g->drawRoundRect(256 + rShake, 58, 208, 162, 8,  rgb565(200, 20, 20));
  }
  if (ko) {
    int wx = (st.fightWinner == 1) ? 14 : 254;
    g->drawRoundRect(wx,     56, 212, 166, 10, kGold);
    g->drawRoundRect(wx + 1, 57, 210, 164, 9,  rgb565(255, 235, 150));
    g->drawRoundRect(wx + 2, 58, 208, 162, 8,  kGold);
  }

  drawFighterSlot(g, leftCh,  120 + lShake, st.fightSpeaker == 1 && !ko, st.mouthLevel, tSec);
  drawFighterSlot(g, rightCh, 360 + rShake, st.fightSpeaker == 2 && !ko, st.mouthLevel, tSec);

  // v1.6.6: SMACK! starburst + floating damage callout on the smacked fighter
  if (!ko && (st.fightSmackSlot == 1 || st.fightSmackSlot == 2) &&
      ((int32_t)(now - st.fightSmackUntilMs) < 0)) {
    float prog = (float)(now - st.fightSmackStartMs) / (float)kSmackFxMsRender;
    prog = constrain(prog, 0.0f, 1.0f);
    int scx = (st.fightSmackSlot == 1) ? 120 : 360;
    int scy = 118;
    int rad = 22 + (int)(prog * 30.0f);
    uint16_t burst = (prog < 0.5f) ? rgb565(255, 235, 90) : rgb565(255, 150, 40);
    for (int k = 0; k < 8; k++) {
      float ang = k * (float)M_PI / 4.0f + 0.3f;
      float ca = cosf(ang), sa = sinf(ang);
      int x1 = scx + (int)(ca * rad * 0.55f), y1 = scy + (int)(sa * rad * 0.55f);
      int x2 = scx + (int)(ca * rad),         y2 = scy + (int)(sa * rad);
      g->drawLine(x1, y1, x2, y2, burst);
      g->drawLine(x1 + 1, y1, x2 + 1, y2, burst);
    }
    g->drawCircle(scx, scy, rad * 2 / 3, rgb565(255, 250, 210));
    // "SMACK!" label
    g->setTextSize(3);
    const char* sm = "SMACK!";
    int sw = (int)strlen(sm) * 18;
    g->setTextColor(rgb565(20, 10, 10));
    g->setCursor(scx - sw / 2 + 2, 86 + 2);
    g->print(sm);
    g->setTextColor(rgb565(255, 225, 60));
    g->setCursor(scx - sw / 2, 86);
    g->print(sm);
    // Floating damage number rising toward the HP bar
    char dmg[8];
    if (st.fightSmackDmg > 0) snprintf(dmg, sizeof(dmg), "-%u", st.fightSmackDmg);
    else                      snprintf(dmg, sizeof(dmg), "BLOCK");
    int dy = 160 - (int)(prog * 70.0f);
    int dw = (int)strlen(dmg) * 18;
    g->setTextSize(3);
    g->setTextColor(rgb565(30, 0, 0));
    g->setCursor(scx - dw / 2 + 2, dy + 2);
    g->print(dmg);
    g->setTextColor(st.fightSmackDmg > 0 ? rgb565(255, 70, 55) : rgb565(120, 200, 255));
    g->setCursor(scx - dw / 2, dy);
    g->print(dmg);
  }

  // Center lightning bolt
  g->fillTriangle(243, 106, 231, 134, 241, 134, rgb565(255, 220, 60));
  g->fillTriangle(239, 132, 249, 132, 237, 158, rgb565(255, 200, 40));

  if (ko) {
    // Bold "K.O.!" stamp over the loser
    int kx = (st.fightWinner == 1) ? 360 : 120;
    g->fillRoundRect(kx - 62, 104, 124, 58, 8, rgb565(150, 12, 12));
    g->drawRoundRect(kx - 62, 104, 124, 58, 8, rgb565(255, 230, 120));
    g->drawRoundRect(kx - 60, 106, 120, 54, 7, rgb565(255, 230, 120));
    g->setTextSize(4);
    g->setTextColor(RGB565_WHITE);
    g->setCursor(kx - 60, 117);
    g->print("K.O.!");
  }

  // ---- Caption / winner banner ----
  String cap;
  uint16_t bCol;
  if (ko) {
    cap = st.bannerText;
    bCol = kGold;
  } else {
    cap = (now < st.bannerUntilMs && st.bannerText.length() > 0)
            ? st.bannerText
            : String("TAP FIGHT AGAIN FOR A NEW BOUT!");
    bCol = (st.fightSpeaker == 1) ? lCol : ((st.fightSpeaker == 2) ? rCol : rgb565(235, 185, 75));
  }
  if (cap.length() > 54) cap = cap.substring(0, 54);
  g->fillRoundRect(12, 226, 456, 26, 8, ko ? rgb565(60, 40, 8) : rgb565(22, 18, 26));
  g->drawRoundRect(12, 226, 456, 26, 8, bCol);
  if (ko) g->drawRoundRect(13, 227, 454, 24, 7, bCol);
  g->setTextSize(ko ? 2 : 1);
  g->setTextColor(ko ? rgb565(255, 225, 110) : rgb565(255, 240, 190));
  if (ko) g->setCursor(240 - (int)cap.length() * 6, 231);
  else    g->setCursor(240 - (int)cap.length() * 3, 235);
  g->print(cap);

  // ---- Round splash ("ROUND 1 - FIGHT!", "ROUND 2!", "FINAL ROUND!") ----
  if (!ko && st.fightSplashText.length() > 0 && ((int32_t)(now - st.fightSplashUntilMs) < 0)) {
    const String& sp = st.fightSplashText;
    g->setTextSize(3);
    int tw = (int)sp.length() * 18;
    int bw = tw + 36;
    if (bw > 440) bw = 440;
    int bx = 240 - bw / 2;
    g->fillRoundRect(bx, 104, bw, 62, 10, rgb565(10, 8, 14));
    g->drawRoundRect(bx, 104, bw, 62, 10, kGold);
    g->drawRoundRect(bx + 2, 106, bw - 4, 58, 9, rgb565(220, 40, 30));
    g->setTextColor(rgb565(255, 220, 90));
    g->setCursor(240 - tw / 2, 122);
    g->print(sp);
  }

  g->fillRect(0, 258, SCREEN_W, 62, rgb565(16, 14, 18));
  g->drawFastHLine(0, 258, SCREEN_W, rgb565(90, 60, 55));
  struct FBtn { const char* l1; const char* l2; uint16_t bg; uint16_t bd; };
  FBtn fb[4] = {
    { "FIGHT",  "AGAIN",    rgb565(160, 48, 28),  rgb565(245, 125, 75) },
    { "PICK",   "FIGHTERS", rgb565(78, 42, 130),  rgb565(180, 140, 245) },
    { "SMACK",  "LEFT",     rgb565(24, 96, 132),  lCol },
    { "SMACK",  "RIGHT",    rgb565(150, 38, 36),  rCol }
  };
  for (int i = 0; i < 4; i++) {
    drawBarButton(g, 6 + i * 118, 114, fb[i].l1, fb[i].l2, fb[i].bg, fb[i].bd, 2);
  }
}

static void drawTapRipple(Arduino_GFX* g, const FaceState& st) {
  uint32_t now = millis();
  if (now >= st.tapUntilMs) return;
  float rem = (float)(st.tapUntilMs - now) / 180.0f; // 1.0 -> 0.0
  float prog = 1.0f - constrain(rem, 0.0f, 1.0f);
  int r = 6 + (int)(prog * 18.0f);
  uint16_t col = lerpColor(90, 235, 255, 255, 255, 255, rem);
  g->drawCircle(st.tapX, st.tapY, r, col);
  if (r > 4) g->drawCircle(st.tapX, st.tapY, r - 2, rgb565(255, 210, 80));
}

// ---------------------------------------------------------------------------
// v1.6.4 Screaming Insult Alarm overlay
// ---------------------------------------------------------------------------
static bool     s_almOverlay = false;
static bool     s_almSnoozeMsg = false;
static char     s_almTime[16] = "";
static uint32_t s_almSnoozeMsgStartMs = 0;

void faceSetAlarmOverlay(bool ringing, const char* timeStr, bool snoozedMsg) {
  s_almOverlay = ringing;
  if (timeStr) { strncpy(s_almTime, timeStr, sizeof(s_almTime) - 1); s_almTime[sizeof(s_almTime) - 1] = 0; }
  if (snoozedMsg && !s_almSnoozeMsg) s_almSnoozeMsgStartMs = millis();
  s_almSnoozeMsg = snoozedMsg;
}

static void drawAlarmButton(Arduino_GFX* g, int x, int y, int w, int h, const char* label,
                            uint16_t bg, uint16_t border) {
  g->fillRoundRect(x, y, w, h, 12, bg);
  for (int i = 0; i < 3; i++) g->drawRoundRect(x + i, y + i, w - 2 * i, h - 2 * i, 12 - i, border);
  g->setTextColor(RGB565_WHITE);
  g->setTextSize(3);
  int tw = strlen(label) * 18;
  if (tw > w - 12) { g->setTextSize(2); tw = strlen(label) * 12; }
  uint8_t sz = 3;
  if (tw > w - 12) sz = 2;
  g->setCursor(x + (w - tw) / 2, y + (h - 8 * sz) / 2);
  g->print(label);
}

static void drawAlarmOverlay(Arduino_GFX* g) {
  uint32_t now = millis();
  if (s_almOverlay) {
    bool phase = ((now / 250) & 1);
    uint16_t bc = phase ? rgb565(255, 20, 20) : rgb565(255, 215, 0);
    for (int i = 0; i < 8; i++) g->drawRect(i, i, SCREEN_W - 2 * i, SCREEN_H - 2 * i, bc);
    // Top flashing banner
    g->fillRect(8, 8, SCREEN_W - 16, 40, phase ? rgb565(190, 10, 10) : rgb565(40, 30, 0));
    g->drawRect(8, 8, SCREEN_W - 16, 40, bc);
    char line[40];
    if (s_almTime[0]) snprintf(line, sizeof(line), "ALARM! WAKE UP!  %s", s_almTime);
    else              snprintf(line, sizeof(line), "ALARM! WAKE UP!");
    g->setTextSize(3);
    g->setTextColor(phase ? RGB565_WHITE : rgb565(255, 225, 60));
    int tw = strlen(line) * 18;
    g->setCursor((SCREEN_W - tw) / 2, 14);
    g->print(line);
    // Big half-asleep buttons
    drawAlarmButton(g, 16, 248, 216, 58, "SHUT UP!", rgb565(205, 15, 15), RGB565_WHITE);
    drawAlarmButton(g, 248, 248, 216, 58, "SNOOZE 5M", rgb565(230, 140, 0), RGB565_WHITE);
  }
  if (s_almSnoozeMsg) {
    if (now - s_almSnoozeMsgStartMs < 3000) {
      g->fillRoundRect(70, 120, 340, 70, 14, rgb565(200, 120, 0));
      g->drawRoundRect(70, 120, 340, 70, 14, RGB565_WHITE);
      g->drawRoundRect(71, 121, 338, 68, 13, RGB565_WHITE);
      g->setTextSize(3);
      g->setTextColor(RGB565_WHITE);
      const char* m = "SNOOZED 5 MIN";
      g->setCursor(240 - (int)strlen(m) * 9, 145);
      g->print(m);
    } else {
      s_almSnoozeMsg = false;
    }
  }
}

void faceRender(const FaceState& st) {
  if (!s_canvas) return;
  if (st.otaActive) {
    drawOtaOverlay(s_canvas, st);
  } else {
    switch (st.screen) {
      case UI_CALIBRATE:      drawCalibrateScreen(s_canvas, st);    break;
      case UI_SETTINGS:       drawSettingsScreen(s_canvas, st);     break;
      case UI_WEATHER:        drawWeatherScreen(s_canvas, st);      break;
      case UI_GAMES:          drawGamesPickerScreen(s_canvas, st);  break;
      case UI_GAME_SPARK:     drawSparkGameScreen(s_canvas, st);    break;
      case UI_GAME_BLACKJACK: drawBlackjackScreen(s_canvas, st);    break;
      case UI_CHILL:         drawChillScreen(s_canvas, st);       break;
      case UI_HIPSTER:            drawHipsterScreen(s_canvas, st);          break;
      case UI_GRUMPY:           drawGrumpyScreen(s_canvas, st);         break;
      case UI_ROSTER:         drawRosterScreen(s_canvas, st);       break;
      case UI_FIGHT:          drawFightScreen(s_canvas, st);        break;
      case UI_FACE:
      default:                drawFaceScreen(s_canvas, st);         break;
    }
    drawTapRipple(s_canvas, st);
  }
  if (!st.otaActive) drawAlarmOverlay(s_canvas);
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  s_canvas->flush();
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
}

FaceHitZone faceHitTest(int16_t x, int16_t y, bool prankBarOpen) {
  // v1.4 Top-bar mode pills (generous y <= 40)
  if (y <= 40) {
    // v1.6.5: ROSTER pill 140..217, FIGHT pill 224..297 (WX / GAME pills removed)
    if (x >= 138 && x <= 220) return HIT_TOP_SWAP;
    if (x >= 221 && x <= 299) return HIT_TOP_FIGHT;
    return HIT_NONE;
  }
  if (y >= 254) {
    if (prankBarOpen) {
      int idx = -1;
      for (int i = 0; i < 6; i++) {
        int bx = prankBtnX(i);
        if (x >= bx - 1 && x < bx + 79) { idx = i; break; }
      }
      switch (idx) {
        case 0: return HIT_PRANK_WATER;
        case 1: return HIT_PRANK_HORN;
        case 2: return HIT_PRANK_WRENCH;
        case 3: return HIT_PRANK_SPLAT;
        case 4: return HIT_PRANK_CAP;
        case 5: return HIT_PRANK_BACK;
        default: return HIT_NONE;
      }
    }
    int idx = -1;
    for (int i = 0; i < 5; i++) {
      int bx = mainBtnX(i);
      if (x >= bx - 2 && x < bx + 95) { idx = i; break; }
    }
    switch (idx) {
      case 0: return HIT_BTN_ROAST;
      case 1: return HIT_BTN_TELL_OFF;
      case 2: return HIT_BTN_PRANKS;
      case 3: return HIT_BTN_HOLD_TALK;
      case 4: return HIT_BTN_SETTINGS;
      default: return HIT_NONE;
    }
  }
  if (y >= 40 && y < 258) {
    // Red snapback cap (sprite rows ~37..98 -> screen y ~85..146 at rest): direct Cap Flip
    if (x >= 186 && x <= 318 && y >= 82 && y <= 146) return HIT_CAP;
    // Close-up Hothead spark plug eye hitboxes: fx=240, eyeY=48+122=170, lx=222, rx=258
    int dlx = x - 222, dly = y - 170;
    if (dlx * dlx + dly * dly <= 22 * 22) return HIT_EYE_LEFT;
    int drx = x - 258, dry = y - 170;
    if (drx * drx + dry * dry <= 22 * 22) return HIT_EYE_RIGHT;
    // Rest of Hothead mascot (terminal + cap + ceramic insulator + hex nut collar)
    if (x >= 155 && x <= 325 && y >= 42 && y <= 257) return HIT_FACE;
  }
  return HIT_NONE;
}

bool settingsHandleTap(int16_t x, int16_t y, bool& outFlipChanged, bool& outResetRage, bool& outStartCal) {
  outFlipChanged = false;
  outResetRage = false;
  outStartCal = false;

  if (y >= 48 && y <= 86) {
    if (x >= 245 && x <= 302) { audioSetVolume(g_cfg.volume - 10); configSave(); return true; }
    if (x >= 404 && x <= 462) { audioSetVolume(g_cfg.volume + 10); configSave(); return true; }
  }
  if (y >= 92 && y <= 130) {
    if (x >= 245 && x <= 302) { g_cfg.brightness = constrain(g_cfg.brightness - 15, 15, 100); configSave(); return true; }
    if (x >= 404 && x <= 462) { g_cfg.brightness = constrain(g_cfg.brightness + 15, 15, 100); configSave(); return true; }
  }
  if (y >= 136 && y <= 174) {
    if (x >= 245 && x <= 302) { g_cfg.micSens = constrain(g_cfg.micSens - 1, 1, 10); configSave(); return true; }
    if (x >= 404 && x <= 462) { g_cfg.micSens = constrain(g_cfg.micSens + 1, 1, 10); configSave(); return true; }
  }
  if (y >= 184 && y <= 226) {
    if (x >= 14  && x <= 100) { g_cfg.micTrigger = !g_cfg.micTrigger; configSave(); return true; }
    if (x >= 105 && x <= 191) { audioPlayCategory(CAT_BOOT); return true; }
    if (x >= 196 && x <= 284) { outStartCal = true; return true; }
    if (x >= 289 && x <= 375) { outResetRage = true; return true; }
    if (x >= 380 && x <= 466) { g_cfg.flipScreen = !g_cfg.flipScreen; configSave(); outFlipChanged = true; return true; }
  }
  if (x >= 334 && x <= 456 && y >= 252 && y <= 294) {
    if (webPortalIsApActive()) webPortalStopAP();
    else webPortalStartAP();
    return true;
  }
  return false;
}
