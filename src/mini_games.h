#pragma once
#include <Arduino.h>

// ---------------------------------------------------------------------------
// Game 1: Whack-a-Spark (30-second arcade game)
// ---------------------------------------------------------------------------
static const int kSparkSlots = 8;

struct SparkSlot {
  int16_t  x, y;
  bool     active;
  uint8_t  colorType;   // 0 = yellow, 1 = cyan
  uint32_t spawnMs;
  uint32_t expireMs;
  uint32_t hitFlashUntilMs;
  int16_t  lastPts;
};

struct SparkGameState {
  bool      running;
  bool      gameOver;
  bool      newHighScore;
  bool      meltdownLoss;
  uint32_t  startMs;
  uint32_t  durationMs;     // 30000 ms
  uint32_t  nextSpawnMs;
  uint16_t  score;
  uint16_t  highScore;
  uint8_t   combo;
  float     gameRage;       // 0..100
  SparkSlot slots[kSparkSlots];
  char      banner[64];
};

// ---------------------------------------------------------------------------
// Game 2: Hothead Blackjack (classic 21 vs. crooked dealer)
// ---------------------------------------------------------------------------
struct BjCard {
  uint8_t rank; // 1=A, 2..10, 11=J, 12=Q, 13=K
  uint8_t suit; // 0=Spades, 1=Hearts, 2=Diamonds, 3=Clubs
};

enum BjPhase : uint8_t {
  BJ_PLAYING = 0,
  BJ_ROUND_OVER
};

struct BlackjackState {
  BjPhase phase;
  BjCard  player[10];
  uint8_t playerCount;
  BjCard  dealer[10];
  uint8_t dealerCount;
  bool    dealerHoleHidden;
  int32_t chips;
  int32_t bet;
  int8_t  outcome;          // 0=none, 1=win, 2=blackjack, -1=lose/bust, 3=push
  char    banner[64];
};

extern SparkGameState g_sparkGame;
extern BlackjackState g_bjGame;

// Whack-a-Spark API
void sparkGameStart();
void sparkGameUpdate(uint32_t now);
// Returns: 0 = nothing, 1 = exit to arcade picker, 2 = back to face
int  sparkGameHandleTap(int16_t x, int16_t y, uint32_t now);

// Blackjack API
void bjGameInit();
void bjGameNewHand();
int  bjHandTotal(const BjCard* cards, uint8_t count, bool hideSecond);
// Returns: 0 = nothing, 1 = back to arcade picker
int  bjGameHandleTap(int16_t x, int16_t y);
