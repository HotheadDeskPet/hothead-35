#include "mini_games.h"
#include "config_store.h"
#include "audio_engine.h"
#include "clip_bank.h"

SparkGameState g_sparkGame = {};
BlackjackState g_bjGame = {};

// 8 spark zones cleanly flanking center Hothead (4 left, 4 right)
static const int16_t kSlotCoords[kSparkSlots][2] = {
  {  54,  80 }, { 116, 128 }, {  54, 178 }, { 116, 226 },
  { 426,  80 }, { 364, 128 }, { 426, 178 }, { 364, 226 }
};

void sparkGameStart() {
  uint32_t now = millis();
  memset(&g_sparkGame, 0, sizeof(g_sparkGame));
  g_sparkGame.running    = true;
  g_sparkGame.gameOver   = false;
  g_sparkGame.startMs    = now;
  g_sparkGame.durationMs = 30000;
  g_sparkGame.nextSpawnMs = now;
  g_sparkGame.highScore  = g_cfg.hsSpark;
  g_sparkGame.gameRage   = 15.0f;
  for (int i = 0; i < kSparkSlots; i++) {
    g_sparkGame.slots[i].x = kSlotCoords[i][0];
    g_sparkGame.slots[i].y = kSlotCoords[i][1];
  }
  strncpy(g_sparkGame.banner, "TAP THE SPARKS BEFORE I BLOW!", sizeof(g_sparkGame.banner) - 1);
  audioPlaySfxOnly(SFX_SPARK_HIT);
}

static void finishSparkGame(bool meltdown) {
  g_sparkGame.running = false;
  g_sparkGame.gameOver = true;
  g_sparkGame.meltdownLoss = meltdown;
  bool beatBest = (g_sparkGame.score > g_cfg.hsSpark);
  if (beatBest) {
    g_cfg.hsSpark = g_sparkGame.score;
    g_sparkGame.highScore = g_sparkGame.score;
    g_sparkGame.newHighScore = true;
    configSaveGames();
    strncpy(g_sparkGame.banner, "NEW RECORD?! YOU'RE CHEATIN', PAL!", sizeof(g_sparkGame.banner) - 1);
    audioPlaySfxAndCategory(SFX_WIN, CAT_ROAST);
  } else if (meltdown) {
    strncpy(g_sparkGame.banner, "YOU BLEW MY GASKET! PATHETIC!", sizeof(g_sparkGame.banner) - 1);
    audioPlaySfxAndCategory(SFX_BUST, CAT_MELTDOWN);
  } else if (g_sparkGame.score >= 150) {
    strncpy(g_sparkGame.banner, "NOT BAD, STILL SLOWER THAN MY GRANDMA!", sizeof(g_sparkGame.banner) - 1);
    audioPlaySfxAndCategory(SFX_WIN, CAT_ROAST);
  } else {
    strncpy(g_sparkGame.banner, "TERRIBLE! STICK TO TURNIN' WRENCHES!", sizeof(g_sparkGame.banner) - 1);
    audioPlaySfxAndCategory(SFX_BUST, CAT_TELL_OFF);
  }
}

void sparkGameUpdate(uint32_t now) {
  if (!g_sparkGame.running || g_sparkGame.gameOver) return;
  now = millis();
  if (now < g_sparkGame.startMs) return;

  uint32_t elapsed = now - g_sparkGame.startMs;
  if (elapsed >= g_sparkGame.durationMs) {
    finishSparkGame(false);
    return;
  }

  // Expire missed sparks
  for (int i = 0; i < kSparkSlots; i++) {
    SparkSlot& sl = g_sparkGame.slots[i];
    if (sl.active && now >= sl.expireMs) {
      sl.active = false;
      g_sparkGame.combo = 0;
      g_sparkGame.gameRage = min(100.0f, g_sparkGame.gameRage + 14.0f);
      audioPlaySfxOnly(SFX_SPARK_MISS);
      if (g_sparkGame.gameRage >= 100.0f) {
        finishSparkGame(true);
        return;
      }
    }
  }

  // Spawn new sparks (gets faster as 30s progresses)
  float progress = (float)elapsed / (float)g_sparkGame.durationMs;
  int maxActive = (progress > 0.65f) ? 3 : ((progress > 0.25f) ? 2 : 1);
  int curActive = 0;
  for (int i = 0; i < kSparkSlots; i++) if (g_sparkGame.slots[i].active) curActive++;

  if (now >= g_sparkGame.nextSpawnMs && curActive < maxActive) {
    int freeIdx[kSparkSlots];
    int freeCount = 0;
    for (int i = 0; i < kSparkSlots; i++) {
      if (!g_sparkGame.slots[i].active) freeIdx[freeCount++] = i;
    }
    if (freeCount > 0) {
      int pick = freeIdx[random(0, freeCount)];
      SparkSlot& sl = g_sparkGame.slots[pick];
      sl.active = true;
      sl.colorType = (uint8_t)random(0, 2);
      sl.spawnMs = now;
      uint32_t life = (uint32_t)(1650 - progress * 550); // 1.65s -> 1.10s
      sl.expireMs = now + life;
      uint32_t gap = (uint32_t)(820 - progress * 380);   // 0.82s -> 0.44s
      g_sparkGame.nextSpawnMs = now + gap;
    }
  }
}

int sparkGameHandleTap(int16_t x, int16_t y, uint32_t now) {
  // Top-right EXIT button during gameplay
  if (x >= 412 && y <= 38) return 1;

  if (g_sparkGame.gameOver) {
    if (y >= 258) {
      if (x < 160) { sparkGameStart(); return 0; }
      if (x < 320) return 1;
      return 2;
    }
    return 0;
  }

  // Check spark hitboxes (generous 38px radius for easy finger taps)
  for (int i = 0; i < kSparkSlots; i++) {
    SparkSlot& sl = g_sparkGame.slots[i];
    if (!sl.active) continue;
    int dx = x - sl.x;
    int dy = y - sl.y;
    if (dx * dx + dy * dy <= 54 * 54) {
      sl.active = false;
      g_sparkGame.combo = min<uint8_t>(5, g_sparkGame.combo + 1);
      int16_t pts = 10 * g_sparkGame.combo;
      g_sparkGame.score += pts;
      g_sparkGame.gameRage = max(10.0f, g_sparkGame.gameRage - 4.0f);
      sl.hitFlashUntilMs = now + 350;
      sl.lastPts = pts;
      audioPlaySfxOnly(SFX_SPARK_HIT);
      return 0;
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Game 2: Hothead Blackjack
// ---------------------------------------------------------------------------
static BjCard s_deck[52];
static uint8_t s_deckIdx = 52;

static void bjShuffleDeck() {
  int k = 0;
  for (uint8_t s = 0; s < 4; s++) {
    for (uint8_t r = 1; r <= 13; r++) {
      s_deck[k].rank = r;
      s_deck[k].suit = s;
      k++;
    }
  }
  for (int i = 51; i > 0; i--) {
    int j = random(0, i + 1);
    BjCard tmp = s_deck[i];
    s_deck[i] = s_deck[j];
    s_deck[j] = tmp;
  }
  s_deckIdx = 0;
}

static BjCard bjDrawCard() {
  if (s_deckIdx >= 46) bjShuffleDeck();
  return s_deck[s_deckIdx++];
}

int bjHandTotal(const BjCard* cards, uint8_t count, bool hideSecond) {
  int total = 0;
  int aces = 0;
  for (uint8_t i = 0; i < count; i++) {
    if (hideSecond && i == 1) continue;
    uint8_t r = cards[i].rank;
    if (r == 1) { total += 11; aces++; }
    else if (r >= 10) { total += 10; }
    else { total += r; }
  }
  while (total > 21 && aces > 0) {
    total -= 10;
    aces--;
  }
  return total;
}

void bjGameInit() {
  g_bjGame.chips = (g_cfg.bjChips > 0) ? g_cfg.bjChips : 500;
  bjShuffleDeck();
  bjGameNewHand();
}

static void bjSettleDealer() {
  g_bjGame.dealerHoleHidden = false;
  while (bjHandTotal(g_bjGame.dealer, g_bjGame.dealerCount, false) < 17 && g_bjGame.dealerCount < 10) {
    g_bjGame.dealer[g_bjGame.dealerCount++] = bjDrawCard();
  }
  int pt = bjHandTotal(g_bjGame.player, g_bjGame.playerCount, false);
  int dt = bjHandTotal(g_bjGame.dealer, g_bjGame.dealerCount, false);
  g_bjGame.phase = BJ_ROUND_OVER;

  if (dt > 21 || pt > dt) {
    g_bjGame.chips += g_bjGame.bet * 2;
    g_bjGame.outcome = 1;
    strncpy(g_bjGame.banner, "YOU'RE COUNTING CARDS, CHEATER!", sizeof(g_bjGame.banner) - 1);
    audioPlaySfxAndCategory(SFX_WIN, CAT_ROAST);
  } else if (pt == dt) {
    g_bjGame.chips += g_bjGame.bet;
    g_bjGame.outcome = 3;
    strncpy(g_bjGame.banner, "PUSH! NOBODY WINS, BORING!", sizeof(g_bjGame.banner) - 1);
    audioPlaySfxOnly(SFX_CARD_DEAL);
  } else {
    g_bjGame.outcome = -1;
    strncpy(g_bjGame.banner, "HAHAHA PAY UP, SUCKER!", sizeof(g_bjGame.banner) - 1);
    audioPlaySfxAndCategory(SFX_BUST, CAT_TELL_OFF);
  }
  g_cfg.bjChips = g_bjGame.chips;
  configSaveGames();
}

void bjGameNewHand() {
  bool autoLoan = false;
  if (g_bjGame.chips < 50) {
    g_bjGame.chips += 200;
    autoLoan = true;
  }
  g_bjGame.bet = 50;
  g_bjGame.chips -= g_bjGame.bet;
  g_bjGame.playerCount = 0;
  g_bjGame.dealerCount = 0;
  g_bjGame.dealerHoleHidden = true;
  g_bjGame.outcome = 0;
  g_bjGame.phase = BJ_PLAYING;

  g_bjGame.player[g_bjGame.playerCount++] = bjDrawCard();
  g_bjGame.dealer[g_bjGame.dealerCount++] = bjDrawCard();
  g_bjGame.player[g_bjGame.playerCount++] = bjDrawCard();
  g_bjGame.dealer[g_bjGame.dealerCount++] = bjDrawCard();

  int pt = bjHandTotal(g_bjGame.player, g_bjGame.playerCount, false);
  if (pt == 21) {
    // Natural Blackjack pays 3:2 ($125 back on $50 bet)
    g_bjGame.dealerHoleHidden = false;
    g_bjGame.phase = BJ_ROUND_OVER;
    g_bjGame.chips += (g_bjGame.bet * 5) / 2;
    g_bjGame.outcome = 2;
    strncpy(g_bjGame.banner, "BLACKJACK?! RIGGED DECK, BULLSHIT!", sizeof(g_bjGame.banner) - 1);
    g_cfg.bjChips = g_bjGame.chips;
    configSaveGames();
    audioPlaySfxAndCategory(SFX_WIN, CAT_ROAST);
    return;
  }

  if (autoLoan) {
    strncpy(g_bjGame.banner, "BROKE?! HERE'S $200 AT 40% VIG!", sizeof(g_bjGame.banner) - 1);
  } else {
    strncpy(g_bjGame.banner, "HIT OR STAND, TOUGH GUY!", sizeof(g_bjGame.banner) - 1);
  }
  g_cfg.bjChips = g_bjGame.chips;
  configSaveGames();
  audioPlaySfxOnly(SFX_CARD_DEAL);
}

int bjGameHandleTap(int16_t x, int16_t y) {
  if (y < 258) return 0;
  // 5 buttons matching main bottom bar: x = 4 + i*95, width 92
  int idx = -1;
  for (int i = 0; i < 5; i++) {
    int bx = 4 + i * 95;
    if (x >= bx - 2 && x < bx + 95) { idx = i; break; }
  }
  if (idx == 4) return 1; // BACK
  if (idx == 3) { bjGameNewHand(); return 0; } // NEW HAND

  if (g_bjGame.phase != BJ_PLAYING) return 0;

  if (idx == 0) { // HIT
    if (g_bjGame.playerCount < 10) {
      g_bjGame.player[g_bjGame.playerCount++] = bjDrawCard();
      int pt = bjHandTotal(g_bjGame.player, g_bjGame.playerCount, false);
      if (pt > 21) {
        g_bjGame.dealerHoleHidden = false;
        g_bjGame.phase = BJ_ROUND_OVER;
        g_bjGame.outcome = -1;
        strncpy(g_bjGame.banner, "BUSTED! HAHAHA PAY UP!", sizeof(g_bjGame.banner) - 1);
        g_cfg.bjChips = g_bjGame.chips;
        configSaveGames();
        audioPlaySfxAndCategory(SFX_BUST, CAT_TELL_OFF);
      } else if (pt == 21) {
        bjSettleDealer();
      } else {
        audioPlaySfxOnly(SFX_CARD_DEAL);
      }
    }
  } else if (idx == 1) { // STAND
    bjSettleDealer();
  } else if (idx == 2) { // DOUBLE
    if (g_bjGame.playerCount == 2 && g_bjGame.chips >= g_bjGame.bet) {
      g_bjGame.chips -= g_bjGame.bet;
      g_bjGame.bet *= 2;
      g_bjGame.player[g_bjGame.playerCount++] = bjDrawCard();
      int pt = bjHandTotal(g_bjGame.player, g_bjGame.playerCount, false);
      if (pt > 21) {
        g_bjGame.dealerHoleHidden = false;
        g_bjGame.phase = BJ_ROUND_OVER;
        g_bjGame.outcome = -1;
        strncpy(g_bjGame.banner, "DOUBLED INTO A BUST! GENIUS!", sizeof(g_bjGame.banner) - 1);
        g_cfg.bjChips = g_bjGame.chips;
        configSaveGames();
        audioPlaySfxAndCategory(SFX_BUST, CAT_TELL_OFF);
      } else {
        bjSettleDealer();
      }
    } else {
      strncpy(g_bjGame.banner, "CAN'T DOUBLE NOW, PAL!", sizeof(g_bjGame.banner) - 1);
      audioPlaySfxOnly(SFX_SPARK_MISS);
    }
  }
  return 0;
}
