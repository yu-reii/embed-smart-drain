#pragma once
#include <stdint.h>

enum class SysState : uint8_t { NORMAL = 0, WATCH = 1, CRITICAL = 2 };
enum class CtrlMode : uint8_t { AUTO = 0, MANUAL = 1 };

inline const char* stateName(SysState s) {
  switch (s) {
    case SysState::NORMAL:   return "NORMAL";
    case SysState::WATCH:    return "WATCH";
    case SysState::CRITICAL: return "CRITICAL";
  }
  return "?";
}
