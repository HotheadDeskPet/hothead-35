#include "roster_pack.h"
#include "board_pins.h"
#include <SD.h>
#include <vector>
#include <map>
#include <algorithm>
#include <esp_system.h>
#include <esp_heap_caps.h>

static const char* kChillDir[SH_CAT_COUNT] = {
  "chill", "munchies", "prank_water", "prank_horn", "prank_wrench",
  "prank_splat", "prank_cap", "talk_reply", "unplug", "plugin",
  "low_batt", "weather", "games"
};

static const char* kChillFallback[SH_CAT_COUNT] = {
  "EASY, MAN... WE'RE ALL GOOD.", "MUNCHIES TIME, BROTHER...",
  "WHOA, FREE SHOWER, MAN.", "EASY ON THE HORN, DUDE.",
  "BONK... KINDA ZEN.", "EXTRA SAUCE, BRO.", "EASY ON THE HAIR, MAN.",
  "I HEAR YA, BROTHER.", "OFF THE GRID, STILL CHILL.",
  "SWEET ELECTRICITY, MAN.", "GETTIN' SLEEPY, BRO...",
  "COZY WEATHER OUT THERE.", "SMOOTH MOVE, DUDE."
};

static const char* kHipsterDir[DM_CAT_COUNT] = {
  "hottake", "factcheck", "prank_water", "prank_horn", "prank_wrench",
  "prank_splat", "prank_cap", "talk_reply", "unplug", "plugin",
  "low_batt", "alert_bambu", "alert_weather", "alert_market"
};

static const char* kHipsterFallback[DM_CAT_COUNT] = {
  "ACTUALLY, THE DATA SAYS OTHERWISE.", "FACT CHECK: CITATION NEEDED!",
  "IS THAT WATER EVEN FILTERED?!", "NOISE ORDINANCE VIOLATION!",
  "OSHA VIOLATION!", "WAS THAT TOMATO NON-GMO?!", "DON'T TOUCH THE MAN-BUN!",
  "INTERESTING... STILL WRONG.", "OFF-GRID & SUSTAINABLE.",
  "IS THIS OUTLET SOLAR?", "NEED INFRASTRUCTURE FUNDING!",
  "BAMBU PRINTER ALERT!", "SEVERE WEATHER WARNING!", "BIG MARKET SWING!"
};

static const char* kGrumpyDir[MG_CAT_COUNT] = {
  "rant", "grouch", "prank_water", "prank_horn", "prank_wrench",
  "prank_splat", "prank_cap", "talk_reply", "unplug", "plugin",
  "low_batt", "alert_bambu", "alert_weather", "alert_market"
};

static const char* kGrumpyFallback[MG_CAT_COUNT] = {
  "TREMENDOUS DESK, FOLKS!", "GET OFF MY LAWN, FOLKS!",
  "CAN'T PUT OUT THIS FIRE!", "NOW THAT'S MY VOLUME!",
  "HARD HEAD, FOLKS!", "WHO MOVED MY STUFF?!", "HANDS OFF THE RED CAP!",
  "TREMENDOUS QUESTION!", "BACK IN MY DAY...",
  "FULL POWER, FOLKS!", "PLUG ME IN, FOLKS!",
  "BAMBU PRINT ALERT!", "SEVERE STORM WARNING!", "HUGE WALL STREET SWING!"
};

// Solo clip banks
static std::vector<String> s_shClips[SH_CAT_COUNT];
static std::vector<int>    s_shBag[SH_CAT_COUNT];
static size_t              s_shBagPos[SH_CAT_COUNT];
static int                 s_shLast[SH_CAT_COUNT];

static std::vector<String> s_dmClips[DM_CAT_COUNT];
static std::vector<int>    s_dmBag[DM_CAT_COUNT];
static size_t              s_dmBagPos[DM_CAT_COUNT];
static int                 s_dmLast[DM_CAT_COUNT];

static std::vector<String> s_mgClips[MG_CAT_COUNT];
static std::vector<int>    s_mgBag[MG_CAT_COUNT];
static size_t              s_mgBagPos[MG_CAT_COUNT];
static int                 s_mgLast[MG_CAT_COUNT];

static char*  s_capBuf = nullptr;
static size_t s_capLen = 0;
static size_t s_capCap = 0;

static void clearCaptions() {
  if (s_capBuf) { free(s_capBuf); s_capBuf = nullptr; }
  s_capLen = 0;
  s_capCap = 0;
}

static String lookupCaption(const String& path, const char* fallback) {
  if (!s_capBuf || s_capLen == 0) return String(fallback);
  const char* p = s_capBuf;
  const char* end = s_capBuf + s_capLen;
  size_t plen = path.length();
  while (p < end) {
    const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
    size_t lLen = nl ? (size_t)(nl - p) : (size_t)(end - p);
    if (lLen > plen + 1 && p[plen] == '|' && memcmp(p, path.c_str(), plen) == 0) {
      size_t cLen = lLen - (plen + 1);
      while (cLen > 0 && (p[plen + 1 + cLen - 1] == '\r' || p[plen + 1 + cLen - 1] == ' ')) cLen--;
      String out;
      out.reserve(cLen);
      for (size_t i = 0; i < cLen; i++) out += p[plen + 1 + i];
      return out;
    }
    if (!nl) break;
    p = nl + 1;
  }
  return String(fallback);
}

// 6 Fight Matchups:
// 0: hothead_chill (0,1), 1: hothead_hipster (0,2), 2: hothead_grumpy (0,3)
// 3: chill_hipster (1,2),     4: chill_grumpy (1,3), 5: hipster_grumpy (2,3)
enum PairIdx : int {
  PAIR_HS = 0,
  PAIR_HD = 1,
  PAIR_HM = 2,
  PAIR_SD = 3,
  PAIR_SM = 4,
  PAIR_DM = 5,
  PAIR_COUNT = 6
};

static std::vector<FightArg> s_pairFights[PAIR_COUNT];
static std::vector<int>      s_pairBag[PAIR_COUNT];
static size_t                s_pairBagPos[PAIR_COUNT];
static int                   s_pairLast[PAIR_COUNT];

static SpriteAsset s_shSolo  = { nullptr, 0, 0 };
static SpriteAsset s_shFight = { nullptr, 0, 0 };
static SpriteAsset s_dmSolo  = { nullptr, 0, 0 };
static SpriteAsset s_dmFight = { nullptr, 0, 0 };
static SpriteAsset s_mgSolo  = { nullptr, 0, 0 };
static SpriteAsset s_mgFight = { nullptr, 0, 0 };

static int pairIndexOf(RosterChar a, RosterChar b) {
  int lo = min((int)a, (int)b);
  int hi = max((int)a, (int)b);
  if (lo == CHAR_HOTHEAD && hi == CHAR_CHILL) return PAIR_HS;
  if (lo == CHAR_HOTHEAD && hi == CHAR_HIPSTER)    return PAIR_HD;
  if (lo == CHAR_HOTHEAD && hi == CHAR_GRUMPY)   return PAIR_HM;
  if (lo == CHAR_CHILL  && hi == CHAR_HIPSTER)    return PAIR_SD;
  if (lo == CHAR_CHILL  && hi == CHAR_GRUMPY)   return PAIR_SM;
  if (lo == CHAR_HIPSTER     && hi == CHAR_GRUMPY)   return PAIR_DM;
  return -1;
}

static int pairIndexFromName(const String& name) {
  if (name == "hothead_chill") return PAIR_HS;
  if (name == "hothead_hipster")    return PAIR_HD;
  if (name == "hothead_grumpy")   return PAIR_HM;
  if (name == "chill_hipster")     return PAIR_SD;
  if (name == "chill_grumpy")    return PAIR_SM;
  if (name == "hipster_grumpy")       return PAIR_DM;
  return -1;
}

static bool isWav(const char* name) {
  String s(name);
  s.toLowerCase();
  return s.endsWith(".wav");
}

static void scanFolder(const String& dirPath, std::vector<String>& dst) {
  if (!g_sdMounted) return;
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  File dir = SD.open(dirPath);
  if (!dir || !dir.isDirectory()) {
    if (dir) dir.close();
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    return;
  }
  File f = dir.openNextFile();
  while (f) {
    if (!f.isDirectory() && isWav(f.name())) {
      String full = String(f.path());
      if (!full.startsWith("/")) full = dirPath + "/" + String(f.name());
      dst.push_back(full);
    }
    f.close();
    f = dir.openNextFile();
  }
  dir.close();
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
}

static void loadCaptionsFile(const char* path) {
  if (!g_sdMounted) return;
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  File f = SD.open(path, FILE_READ);
  if (!f) {
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    return;
  }
  size_t fsz = f.size();
  if (fsz > 0 && fsz < 131072) {
    size_t need = s_capLen + fsz + 2;
    if (need > s_capCap) {
      size_t newCap = max(need + 4096, s_capCap * 2);
      char* nb = (char*)heap_caps_malloc(newCap, MALLOC_CAP_SPIRAM);
      if (nb) {
        if (s_capBuf && s_capLen > 0) memcpy(nb, s_capBuf, s_capLen);
        if (s_capBuf) free(s_capBuf);
        s_capBuf = nb;
        s_capCap = newCap;
      }
    }
    if (s_capBuf && s_capLen + fsz + 2 <= s_capCap) {
      size_t got = f.read((uint8_t*)(s_capBuf + s_capLen), fsz);
      s_capLen += got;
      s_capBuf[s_capLen++] = '\n';
      s_capBuf[s_capLen] = 0;
    }
  }
  f.close();
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
}

static void parseFightTurns(const String& line, int startPos, FightArg& arg) {
  arg.turnCount = 0;
  int cur = startPos;
  while (cur < (int)line.length() && arg.turnCount < 3) {
    int nxt = line.indexOf('|', cur);
    String seg = (nxt < 0) ? line.substring(cur) : line.substring(cur, nxt);
    int s1 = seg.indexOf(';');
    int s2 = (s1 >= 0) ? seg.indexOf(';', s1 + 1) : -1;
    if (s1 > 0 && s2 > s1) {
      FightTurn& t = arg.turns[arg.turnCount++];
      t.speaker = seg.charAt(0);
      t.path    = seg.substring(s1 + 1, s2);
      t.caption = seg.substring(s2 + 1);
    }
    if (nxt < 0) break;
    cur = nxt + 1;
  }
}

static void loadAllFights() {
  for (int p = 0; p < PAIR_COUNT; p++) {
    s_pairFights[p].clear();
    s_pairBag[p].clear();
    s_pairBagPos[p] = 0;
    s_pairLast[p] = -1;
  }
  if (!g_sdMounted) return;

  // 1) v1.5 Hothead vs Chill: /fights/manifest.txt -> id|turnCount|S;/fights/...;CAP|...
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  File f1 = SD.open("/fights/manifest.txt", FILE_READ);
  if (f1) {
    while (f1.available()) {
      String line = f1.readStringUntil('\n');
      line.trim();
      if (line.length() < 6) continue;
      int p1 = line.indexOf('|');
      if (p1 < 0) continue;
      int p2 = line.indexOf('|', p1 + 1);
      if (p2 < 0) continue;
      FightArg arg;
      arg.id = line.substring(0, p1);
      parseFightTurns(line, p2 + 1, arg);
      if (arg.turnCount > 0) s_pairFights[PAIR_HS].push_back(arg);
    }
    f1.close();
  }

  // 2) v1.6 5 new matchups: /fights_v16/manifest.txt -> pair|id|turnCount|D;/fights_v16/...;CAP|...
  File f2 = SD.open("/fights_v16/manifest.txt", FILE_READ);
  if (f2) {
    while (f2.available()) {
      String line = f2.readStringUntil('\n');
      line.trim();
      if (line.length() < 8) continue;
      int p1 = line.indexOf('|');
      if (p1 < 0) continue;
      int p2 = line.indexOf('|', p1 + 1);
      if (p2 < 0) continue;
      int p3 = line.indexOf('|', p2 + 1);
      if (p3 < 0) continue;
      int pi = pairIndexFromName(line.substring(0, p1));
      if (pi < 0 || pi >= PAIR_COUNT) continue;
      FightArg arg;
      arg.id = line.substring(p1 + 1, p2);
      parseFightTurns(line, p3 + 1, arg);
      if (arg.turnCount > 0) s_pairFights[pi].push_back(arg);
    }
    f2.close();
  }
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
}

static void loadSdSprite(const char* path, SpriteAsset& out) {
  if (out.buf) { free(out.buf); out.buf = nullptr; out.w = 0; out.h = 0; }
  if (!g_sdMounted) return;
  if (g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  File f = SD.open(path, FILE_READ);
  if (!f) {
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    Serial.printf("[ROSTER] Sprite not found on SD: %s\n", path);
    return;
  }
  uint16_t hdr[2] = { 0, 0 };
  if (f.read((uint8_t*)hdr, 4) != 4 || hdr[0] == 0 || hdr[1] == 0 || hdr[0] > SCREEN_W || hdr[1] > SCREEN_H) {
    f.close();
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    return;
  }
  size_t bytes = (size_t)hdr[0] * (size_t)hdr[1] * sizeof(uint16_t);
  uint16_t* buf = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  if (!buf) {
    f.close();
    if (g_spiMutex) xSemaphoreGive(g_spiMutex);
    Serial.printf("[ROSTER] PSRAM alloc failed (%u B) for %s\n", (unsigned)bytes, path);
    return;
  }
  size_t got = f.read((uint8_t*)buf, bytes);
  f.close();
  if (g_spiMutex) xSemaphoreGive(g_spiMutex);
  if (got != bytes) {
    free(buf);
    return;
  }
  out.buf = buf;
  out.w   = hdr[0];
  out.h   = hdr[1];
  Serial.printf("[ROSTER] Loaded %s (%ux%u, %u B in PSRAM)\n", path, out.w, out.h, (unsigned)bytes);
}

void chillPackInit() {
  clearCaptions();

  for (int c = 0; c < SH_CAT_COUNT; c++) {
    s_shClips[c].clear(); s_shBag[c].clear(); s_shBagPos[c] = 0; s_shLast[c] = -1;
    if (g_sdMounted) scanFolder(String("/chill/") + kChillDir[c], s_shClips[c]);
  }
  for (int c = 0; c < DM_CAT_COUNT; c++) {
    s_dmClips[c].clear(); s_dmBag[c].clear(); s_dmBagPos[c] = 0; s_dmLast[c] = -1;
    if (g_sdMounted) scanFolder(String("/hipster/") + kHipsterDir[c], s_dmClips[c]);
  }
  for (int c = 0; c < MG_CAT_COUNT; c++) {
    s_mgClips[c].clear(); s_mgBag[c].clear(); s_mgBagPos[c] = 0; s_mgLast[c] = -1;
    if (g_sdMounted) scanFolder(String("/grumpy/") + kGrumpyDir[c], s_mgClips[c]);
  }

  loadCaptionsFile("/chill/captions.txt");
  loadCaptionsFile("/hipster/captions.txt");
  loadCaptionsFile("/grumpy/captions.txt");
  loadAllFights();

  loadSdSprite("/ui/chill_solo.rgb565",  s_shSolo);
  loadSdSprite("/ui/chill_fight.rgb565", s_shFight);
  loadSdSprite("/ui/hipster_solo.rgb565",     s_dmSolo);
  loadSdSprite("/ui/hipster_fight.rgb565",    s_dmFight);
  loadSdSprite("/ui/grumpy_solo.rgb565",    s_mgSolo);
  loadSdSprite("/ui/grumpy_fight.rgb565",   s_mgFight);

  Serial.printf("[ROSTER] Indexed solo clips: Chill=%d Hipster=%d GRUMPY=%d | Total fights=%d (HS=%d DM=%d HD=%d HM=%d SD=%d SM=%d)\n",
                chillTotalClips(), hipsterTotalClips(), grumpyTotalClips(), rosterTotalFightCount(),
                (int)s_pairFights[PAIR_HS].size(), (int)s_pairFights[PAIR_DM].size(),
                (int)s_pairFights[PAIR_HD].size(), (int)s_pairFights[PAIR_HM].size(),
                (int)s_pairFights[PAIR_SD].size(), (int)s_pairFights[PAIR_SM].size());
}

static void refillBag(std::vector<int>& bag, size_t& pos, int& last, int n) {
  bag.resize(n);
  for (int i = 0; i < n; i++) bag[i] = i;
  for (int i = n - 1; i > 0; i--) {
    int j = (int)(esp_random() % (uint32_t)(i + 1));
    std::swap(bag[i], bag[j]);
  }
  if (n > 1 && bag[0] == last) {
    int j = 1 + (int)(esp_random() % (uint32_t)(n - 1));
    std::swap(bag[0], bag[j]);
  }
  pos = 0;
}

static bool pickFromBank(std::vector<String>& clips, std::vector<int>& bag, size_t& pos, int& last,
                         const char* fallback, String& outPath, String& outCaption) {
  if (clips.empty()) return false;
  int n = (int)clips.size();
  if ((int)bag.size() != n) { bag.clear(); pos = 0; }
  if (pos >= bag.size()) refillBag(bag, pos, last, n);
  int pick = bag[pos++];
  if (pick < 0 || pick >= n) pick = 0;
  last = pick;
  outPath = clips[pick];
  outCaption = lookupCaption(outPath, fallback);
  return true;
}

// Chill
bool chillPackReady() { return g_sdMounted && (chillTotalClips() > 0 || chillFightCount() > 0); }
int  chillTotalClips() { int t = 0; for (int c = 0; c < SH_CAT_COUNT; c++) t += (int)s_shClips[c].size(); return t; }
int  chillCategoryCount(ChillCat cat) { return (cat < SH_CAT_COUNT) ? (int)s_shClips[cat].size() : 0; }
int  chillFightCount() { return (int)s_pairFights[PAIR_HS].size(); }
bool chillPickClip(ChillCat cat, String& outPath, String& outCaption) {
  if (cat >= SH_CAT_COUNT) return false;
  return pickFromBank(s_shClips[cat], s_shBag[cat], s_shBagPos[cat], s_shLast[cat], kChillFallback[cat], outPath, outCaption);
}
bool chillPickFight(FightArg& outArg) { return rosterPickFight(CHAR_HOTHEAD, CHAR_CHILL, outArg); }

// Hipster
bool hipsterPackReady() { return g_sdMounted && hipsterTotalClips() > 0; }
int  hipsterTotalClips() { int t = 0; for (int c = 0; c < DM_CAT_COUNT; c++) t += (int)s_dmClips[c].size(); return t; }
bool hipsterPickClip(HipsterCat cat, String& outPath, String& outCaption) {
  if (cat >= DM_CAT_COUNT) return false;
  return pickFromBank(s_dmClips[cat], s_dmBag[cat], s_dmBagPos[cat], s_dmLast[cat], kHipsterFallback[cat], outPath, outCaption);
}

// GRUMPY
bool grumpyPackReady() { return g_sdMounted && grumpyTotalClips() > 0; }
int  grumpyTotalClips() { int t = 0; for (int c = 0; c < MG_CAT_COUNT; c++) t += (int)s_mgClips[c].size(); return t; }
bool grumpyPickClip(GrumpyCat cat, String& outPath, String& outCaption) {
  if (cat >= MG_CAT_COUNT) return false;
  return pickFromBank(s_mgClips[cat], s_mgBag[cat], s_mgBagPos[cat], s_mgLast[cat], kGrumpyFallback[cat], outPath, outCaption);
}

// 4-Character Roster Fights
int rosterFightCount(RosterChar a, RosterChar b) {
  int pi = pairIndexOf(a, b);
  return (pi >= 0) ? (int)s_pairFights[pi].size() : 0;
}

int rosterTotalFightCount() {
  int t = 0;
  for (int p = 0; p < PAIR_COUNT; p++) t += (int)s_pairFights[p].size();
  return t;
}

bool rosterPickFight(RosterChar a, RosterChar b, FightArg& outArg) {
  int pi = pairIndexOf(a, b);
  if (pi < 0 || s_pairFights[pi].empty()) return false;
  int n = (int)s_pairFights[pi].size();
  if ((int)s_pairBag[pi].size() != n) { s_pairBag[pi].clear(); s_pairBagPos[pi] = 0; }
  if (s_pairBagPos[pi] >= s_pairBag[pi].size()) refillBag(s_pairBag[pi], s_pairBagPos[pi], s_pairLast[pi], n);
  int pick = s_pairBag[pi][s_pairBagPos[pi]++];
  if (pick < 0 || pick >= n) pick = 0;
  s_pairLast[pi] = pick;
  outArg = s_pairFights[pi][pick];
  return true;
}

const char* rosterCharName(RosterChar c) {
  switch (c) {
    case CHAR_HOTHEAD: return "HOTHEAD";
    case CHAR_CHILL:  return "CHILL";
    case CHAR_HIPSTER:     return "HIPSTER";
    case CHAR_GRUMPY:    return "GRUMPY";
    default:           return "HOTHEAD";
  }
}

char rosterCharCode(RosterChar c) {
  switch (c) {
    case CHAR_HOTHEAD: return 'H';
    case CHAR_CHILL:  return 'S';
    case CHAR_HIPSTER:     return 'D';
    case CHAR_GRUMPY:    return 'M';
    default:           return 'H';
  }
}

RosterChar rosterCharFromCode(char ch) {
  if (ch == 'S' || ch == 's') return CHAR_CHILL;
  if (ch == 'D' || ch == 'd') return CHAR_HIPSTER;
  if (ch == 'M' || ch == 'm') return CHAR_GRUMPY;
  return CHAR_HOTHEAD;
}

const SpriteAsset& chillSoloSprite()  { return s_shSolo;  }
const SpriteAsset& chillFightSprite() { return s_shFight; }
const SpriteAsset& hipsterSoloSprite()     { return s_dmSolo;  }
const SpriteAsset& hipsterFightSprite()    { return s_dmFight; }
const SpriteAsset& grumpySoloSprite()    { return s_mgSolo;  }
const SpriteAsset& grumpyFightSprite()   { return s_mgFight; }
