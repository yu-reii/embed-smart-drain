#pragma once
#include "app.h"

void    actuatorsInit();
void    setGatePercent(uint8_t pct);   // 0 / 50 / 100
void    setPump(bool on);
void    setDial(SysState s);
uint8_t gatePercent();
bool    valveIsOpen();
void    noteNodeValve(int8_t v);       // VALVE_AT_NODE: สถานะวาล์วที่ Node รายงาน (1/0, -1 = ไม่รู้)                 // วาล์วเปิดอยู่จริงไหม (หรือประตู servo เปิด > 0%)
bool    pumpIsOn();
void    pumpSafetyTick();              // เรียกเป็นระยะ: ตัดปั๊มถ้าทำงานนานเกิน
bool    pumpResting();
