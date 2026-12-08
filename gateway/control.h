#pragma once
// State machine การตัดสินใจ (เขียนแบบไม่พึ่ง Arduino เพื่อทดสอบบนคอมได้)
#include <stdint.h>
#include "config.h"
#include "state_types.h"

struct CtrlInputs {
  uint32_t nowMs;
  bool     levelValid;   // มีค่าระดับน้ำจาก Node แล้ว
  bool     nodeTimeout;  // Node เงียบเกิน NODE_TIMEOUT_MS
  float    levelCm;
  bool     aiRan;        // รอบนี้มีผล AI ใหม่
  float    clogProb;
};

struct CtrlOutput {
  SysState    state;
  bool        changed;
  const char* reason;
};

class Controller {
 public:
  void       restore(SysState s, uint32_t nowMs);
  CtrlOutput step(const CtrlInputs& in);
  bool       wantAi(uint32_t nowMs, bool levelValid, float levelCm) const;
  void       noteAiRun(uint32_t nowMs) { lastAiMs_ = nowMs; aiEverRan_ = true; }

  SysState state() const { return state_; }
  int      clogStreak() const { return clogStreak_; }
  int      clearStreak() const { return clearStreak_; }
  uint32_t enteredMs() const { return enteredMs_; }

  static uint8_t gateFor(SysState s) { return s == SysState::CRITICAL ? 100 : s == SysState::WATCH ? 50 : 0; }
  static bool    pumpFor(SysState s) { return s == SysState::CRITICAL; }

 private:
  SysState state_ = SysState::NORMAL;
  uint32_t enteredMs_ = 0;
  uint32_t lastAiMs_ = 0;
  bool     aiEverRan_ = false;
  int      clogStreak_ = 0;
  int      clearStreak_ = 0;
};
