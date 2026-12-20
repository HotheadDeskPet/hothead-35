#pragma once
#include <Arduino.h>

enum ClipCategory : uint8_t {
  CAT_POKE_EYE = 0,
  CAT_POKE_FACE,
  CAT_ROAST,
  CAT_TELL_OFF,
  CAT_NOISE,
  CAT_MELTDOWN,
  CAT_BOOT,
  CAT_NO_WIFI,
  CAT_COUNT
};

struct ClipEntry {
  String path;
  bool onSD;
};

void clipBankInit();
int  clipBankTotalCount();
int  clipBankCategoryCount(ClipCategory cat);
bool clipBankPickRandom(ClipCategory cat, ClipEntry& out);
const char* clipCategoryName(ClipCategory cat);
