#include "control.h"

void Controller::restore(SysState s, uint32_t nowMs) {
  state_ = s;
  enteredMs_ = nowMs;
}

bool Controller::wantAi(uint32_t nowMs, bool levelValid, float levelCm) const {
  if (aiEverRan_ && nowMs - lastAiMs_ < AI_MIN_INTERVAL_MS) return false;
  // น้ำเริ่มสูง หรืออยู่ในโหมดวิกฤต (ต้องดูว่าขยะหายหรือยัง) → รัน AI
  if (state_ == SysState::CRITICAL) return true;
  if (levelValid && levelCm >= LEVEL_WATCH_CM - LEVEL_HYST_CM) return true;
  // น้ำปกติ: รันห่าง ๆ ไว้แสดงบน dashboard
  if (AI_IDLE_INTERVAL_MS > 0 && (!aiEverRan_ || nowMs - lastAiMs_ >= AI_IDLE_INTERVAL_MS)) return true;
  return false;
}

CtrlOutput Controller::step(const CtrlInputs& in) {
  if (in.aiRan) {
    if (in.clogProb >= AI_CLOG_THRESHOLD) { clogStreak_++; clearStreak_ = 0; }
    else                                  { clearStreak_++; clogStreak_ = 0; }
  }
  const bool clogConfirmed  = clogStreak_ >= AI_CONFIRM_FRAMES;
  const bool clearConfirmed = clearStreak_ >= AI_CONFIRM_FRAMES;

  SysState next = state_;
  const char* reason = "";

  if (in.nodeTimeout) {
    // Fail-safe: ไม่รู้ระดับน้ำ → เปิดประตูครึ่งหนึ่งไว้ก่อน (ถ้าวิกฤตอยู่ก็คงวิกฤต)
    if (state_ != SysState::CRITICAL) { next = SysState::WATCH; reason = "node_timeout"; }
  } else if (in.levelValid) {
    const float lv = in.levelCm;
    const bool high = lv >= LEVEL_HIGH_CM;
    switch (state_) {
      case SysState::NORMAL:
        if (high && clogConfirmed)    { next = SysState::CRITICAL; reason = "level_high+clogged"; }
        else if (lv >= LEVEL_WATCH_CM) { next = SysState::WATCH; reason = "level>=watch"; }
        break;
      case SysState::WATCH:
        if (high && clogConfirmed)                     { next = SysState::CRITICAL; reason = "level_high+clogged"; }
        else if (lv < LEVEL_WATCH_CM - LEVEL_HYST_CM)  { next = SysState::NORMAL; reason = "level_back_normal"; }
        break;
      case SysState::CRITICAL: {
        const bool held = in.nowMs - enteredMs_ >= CRITICAL_MIN_HOLD_MS;
        const bool drained = lv < LEVEL_HIGH_CM - LEVEL_HYST_CM;
        if (held && (drained || clearConfirmed)) {
          if (lv < LEVEL_WATCH_CM - LEVEL_HYST_CM) { next = SysState::NORMAL; reason = "recovered"; }
          else { next = SysState::WATCH; reason = drained ? "level_dropping" : "grate_cleared"; }
        }
        break;
      }
    }
  }

  CtrlOutput out{next, next != state_, reason};
  if (out.changed) {
    state_ = next;
    enteredMs_ = in.nowMs;
  }
  return out;
}
