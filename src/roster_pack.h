#pragma once
#include <Arduino.h>

enum RosterChar : uint8_t {
  CHAR_HOTHEAD = 0,
  CHAR_CHILL  = 1,
  CHAR_HIPSTER     = 2,
  CHAR_GRUMPY    = 3,
  CHAR_COUNT   = 4
};

enum ChillCat : uint8_t {
  SH_CHILL = 0,
  SH_MUNCHIES,
  SH_PRANK_WATER,
  SH_PRANK_HORN,
  SH_PRANK_WRENCH,
  SH_PRANK_SPLAT,
  SH_PRANK_CAP,
  SH_TALK_REPLY,
  SH_UNPLUG,
  SH_PLUGIN,
  SH_LOW_BATT,
  SH_WEATHER,
  SH_GAMES,
  SH_CAT_COUNT
};

enum HipsterCat : uint8_t {
  DM_HOTTAKE = 0,
  DM_FACTCHECK,
  DM_PRANK_WATER,
  DM_PRANK_HORN,
  DM_PRANK_WRENCH,
  DM_PRANK_SPLAT,
  DM_PRANK_CAP,
  DM_TALK_REPLY,
  DM_UNPLUG,
  DM_PLUGIN,
  DM_LOW_BATT,
  DM_ALERT_BAMBU,
  DM_ALERT_WEATHER,
  DM_ALERT_MARKET,
  DM_CAT_COUNT
};

enum GrumpyCat : uint8_t {
  MG_RANT = 0,
  MG_GROUCH,
  MG_PRANK_WATER,
  MG_PRANK_HORN,
  MG_PRANK_WRENCH,
  MG_PRANK_SPLAT,
  MG_PRANK_CAP,
  MG_TALK_REPLY,
  MG_UNPLUG,
  MG_PLUGIN,
  MG_LOW_BATT,
  MG_ALERT_BAMBU,
  MG_ALERT_WEATHER,
  MG_ALERT_MARKET,
  MG_CAT_COUNT
};

struct FightTurn {
  char speaker;   // 'H' = Hothead, 'S' = Chill, 'D' = Hipster, 'M' = GRUMPY
  String path;    // SD path e.g. "/fights/f01_1_hh.wav" or "/fights_v16/hipster_grumpy_01_1_hp.wav"
  String caption; // On-screen banner caption
};

struct FightArg {
  String id;
  uint8_t turnCount;
  FightTurn turns[3];
};

struct SpriteAsset {
  uint16_t* buf;
  uint16_t w;
  uint16_t h;
};

void chillPackInit();

// Chill (v1.5)
bool chillPackReady();
int  chillTotalClips();
int  chillCategoryCount(ChillCat cat);
int  chillFightCount();
bool chillPickClip(ChillCat cat, String& outPath, String& outCaption);
bool chillPickFight(FightArg& outArg);

// Hipster & GRUMPY (v1.6)
bool hipsterPackReady();
int  hipsterTotalClips();
bool hipsterPickClip(HipsterCat cat, String& outPath, String& outCaption);

bool grumpyPackReady();
int  grumpyTotalClips();
bool grumpyPickClip(GrumpyCat cat, String& outPath, String& outCaption);

// 4-Character 6-Matchup Fight Roster (v1.6)
int  rosterFightCount(RosterChar a, RosterChar b);
int  rosterTotalFightCount();
bool rosterPickFight(RosterChar a, RosterChar b, FightArg& outArg);
const char* rosterCharName(RosterChar c);
char        rosterCharCode(RosterChar c);
RosterChar  rosterCharFromCode(char ch);

// PSRAM Sprites
const SpriteAsset& chillSoloSprite();
const SpriteAsset& chillFightSprite();
const SpriteAsset& hipsterSoloSprite();
const SpriteAsset& hipsterFightSprite();
const SpriteAsset& grumpySoloSprite();
const SpriteAsset& grumpyFightSprite();
