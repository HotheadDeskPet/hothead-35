#include "clip_bank.h"
#include "board_pins.h"
#include <LittleFS.h>
#include <SD.h>
#include <vector>
#include <algorithm>
#include <esp_system.h>

static const char* kCatDir[CAT_COUNT] = {
  "poke_eye",
  "poke_face",
  "roast",
  "tell_off",
  "noise_interrupt",
  "meltdown",
  "boot_wake",
  "no_wifi"
};

static std::vector<ClipEntry> s_clips[CAT_COUNT];
// Per-category shuffle bag: every clip plays once before any repeat.
static std::vector<int> s_bag[CAT_COUNT];
static size_t s_bagPos[CAT_COUNT];
static int s_lastPlayed[CAT_COUNT];

const char* clipCategoryName(ClipCategory cat) {
  if (cat >= CAT_COUNT) return "unknown";
  return kCatDir[cat];
}

static bool isWavFile(const char* name) {
  String s(name);
  s.toLowerCase();
  return s.endsWith(".wav");
}

static void scanFolder(fs::FS& fs, const String& dirPath, ClipCategory cat, bool onSD) {
  if (onSD && g_spiMutex) xSemaphoreTake(g_spiMutex, portMAX_DELAY);
  File dir = fs.open(dirPath);
  if (!dir || !dir.isDirectory()) {
    if (dir) dir.close();
    if (onSD && g_spiMutex) xSemaphoreGive(g_spiMutex);
    return;
  }
  File f = dir.openNextFile();
  while (f) {
    if (!f.isDirectory() && isWavFile(f.name())) {
      String full = String(f.path());
      if (!full.startsWith("/")) full = dirPath + "/" + String(f.name());
      s_clips[cat].push_back({ full, onSD });
    }
    f.close();
    f = dir.openNextFile();
  }
  dir.close();
  if (onSD && g_spiMutex) xSemaphoreGive(g_spiMutex);
}

void clipBankInit() {
  for (int c = 0; c < CAT_COUNT; c++) {
    s_clips[c].clear();
    s_bag[c].clear();
    s_bagPos[c] = 0;
    s_lastPlayed[c] = -1;
    if (g_littleFsMounted) {
      scanFolder(LittleFS, String("/clips/") + kCatDir[c], (ClipCategory)c, false);
    }
    if (g_sdMounted) {
      scanFolder(SD, String("/hothead/") + kCatDir[c], (ClipCategory)c, true);
    }
  }
  Serial.printf("[CLIPS] Indexed %d total voice clips across %d categories\n",
                clipBankTotalCount(), (int)CAT_COUNT);
}

int clipBankTotalCount() {
  int total = 0;
  for (int c = 0; c < CAT_COUNT; c++) total += (int)s_clips[c].size();
  return total;
}

int clipBankCategoryCount(ClipCategory cat) {
  if (cat >= CAT_COUNT) return 0;
  return (int)s_clips[cat].size();
}

static void refillBag(ClipCategory cat, int n) {
  s_bag[cat].resize(n);
  for (int i = 0; i < n; i++) s_bag[cat][i] = i;
  // Fisher-Yates shuffle with the hardware RNG
  for (int i = n - 1; i > 0; i--) {
    int j = (int)(esp_random() % (uint32_t)(i + 1));
    std::swap(s_bag[cat][i], s_bag[cat][j]);
  }
  // Don't start a new bag with the clip that ended the previous one
  if (n > 1 && s_bag[cat][0] == s_lastPlayed[cat]) {
    int j = 1 + (int)(esp_random() % (uint32_t)(n - 1));
    std::swap(s_bag[cat][0], s_bag[cat][j]);
  }
  s_bagPos[cat] = 0;
}

bool clipBankPickRandom(ClipCategory cat, ClipEntry& out) {
  if (cat >= CAT_COUNT || s_clips[cat].empty()) return false;
  int n = (int)s_clips[cat].size();
  if ((int)s_bag[cat].size() != n) {
    s_bag[cat].clear();
    s_bagPos[cat] = 0;
  }
  if (s_bagPos[cat] >= s_bag[cat].size()) refillBag(cat, n);
  int pick = s_bag[cat][s_bagPos[cat]++];
  if (pick < 0 || pick >= n) pick = 0;
  s_lastPlayed[cat] = pick;
  out = s_clips[cat][pick];
  return true;
}
