// ตัวระบายน้ำ (solenoid valve ผ่านรีเลย์ หรือ servo ประตู), ปั๊มผ่านรีเลย์, servo หน้าปัด (ถ้ามี)
#include "actuators.h"
#include <ESP32Servo.h>

#if !GATE_TYPE_VALVE
static Servo gateServo;
#endif
#if USE_DIAL_SERVO
static Servo dialServo;
static uint32_t dialDetachAt = 0;
#endif

static uint8_t gatePct = 0;
static bool pumpOn = false;
static uint32_t pumpOnSince = 0, pumpRestUntil = 0;

// เขียนขารีเลย์ตามชนิด active-high / active-low
static void writeRelay(int pin, bool on, bool activeHigh) {
  digitalWrite(pin, (on == activeHigh) ? HIGH : LOW);
}

static void initRelay(int pin, bool activeHigh) {
  writeRelay(pin, false, activeHigh);   // ตั้งระดับ "ปิด" ก่อน pinMode กันรีเลย์กระตุกตอนบูต
  pinMode(pin, OUTPUT);
  writeRelay(pin, false, activeHigh);
}

static int8_t nodeValve = -1;   // สถานะวาล์วที่ Node รายงาน (VALVE_AT_NODE)
void noteNodeValve(int8_t v) { if (v >= 0) nodeValve = v; }

void actuatorsInit() {
#if USE_PUMP
  initRelay(PIN_PUMP, PUMP_ACTIVE_HIGH);
#endif
#if GATE_TYPE_VALVE && !VALVE_AT_NODE
  initRelay(PIN_VALVE, VALVE_ACTIVE_HIGH);
#endif

#if !GATE_TYPE_VALVE || USE_DIAL_SERVO
  // กล้องใช้ LEDC timer 0 → ให้ servo ใช้ timer 1 และ 2
  ESP32PWM::allocateTimer(1);
  ESP32PWM::allocateTimer(2);
#endif
#if !GATE_TYPE_VALVE
  gateServo.setPeriodHertz(50);
  gateServo.attach(PIN_SERVO_GATE, 500, 2400);
#endif
#if USE_DIAL_SERVO
  dialServo.setPeriodHertz(50);
  dialServo.attach(PIN_SERVO_DIAL, 500, 2400);
#endif
}

void setGatePercent(uint8_t pct) {
  pct = pct >= 100 ? 100 : pct >= 50 ? 50 : 0;
#if GATE_TYPE_VALVE
  // วาล์วเปิด/ปิดได้อย่างเดียว: 50% (เฝ้าระวัง) เปิดหรือไม่ ขึ้นกับ VALVE_OPEN_AT_WATCH
  bool open = VALVE_OPEN_AT_WATCH ? (pct > 0) : (pct >= 100);
#if VALVE_AT_NODE
  // Node เป็นคนสั่งรีเลย์ — ตรงนี้แค่จำว่าระบบ "อยากให้วาล์วเปิด" คำสั่งจริงส่งไปกับ ACK
  if (pct != gatePct) Serial.printf("[ACT] ต้องการวาล์ว%s (สั่งผ่าน Node)\n", open ? "เปิด" : "ปิด");
#else
  writeRelay(PIN_VALVE, open, VALVE_ACTIVE_HIGH);
  if (pct != gatePct) Serial.printf("[ACT] วาล์ว %s (สั่ง %u%%)\n", open ? "เปิด" : "ปิด", pct);
#endif
#else
  uint8_t angle = pct == 100 ? GATE_ANGLE_100 : pct == 50 ? GATE_ANGLE_50 : GATE_ANGLE_0;
  gateServo.write(angle);
  if (pct != gatePct) Serial.printf("[ACT] ประตู %u%% (มุม %u)\n", pct, angle);
#endif
  gatePct = pct;
}

bool valveIsOpen() {
#if VALVE_AT_NODE
  return nodeValve == 1;   // เชื่อสถานะจริงที่ Node รายงาน
#elif GATE_TYPE_VALVE
  return VALVE_OPEN_AT_WATCH ? (gatePct > 0) : (gatePct >= 100);
#else
  return gatePct > 0;
#endif
}

void setPump(bool on) {
  if (on && pumpResting()) on = false;   // ช่วงพักปั๊ม ห้ามเปิด
#if !USE_PUMP
  on = false;
#endif
  if (on && !pumpOn) pumpOnSince = millis();
  if (on != pumpOn) Serial.printf("[ACT] ปั๊ม %s\n", on ? "ON" : "OFF");
  pumpOn = on;
#if USE_PUMP
  writeRelay(PIN_PUMP, on, PUMP_ACTIVE_HIGH);
#endif
}

void setDial(SysState s) {
#if USE_DIAL_SERVO
  uint8_t a = DIAL_ANGLE_NORMAL;
  if (s == SysState::WATCH) a = DIAL_ANGLE_WATCH;
  else if (s == SysState::CRITICAL) a = DIAL_ANGLE_CRITICAL;
  if (!dialServo.attached()) dialServo.attach(PIN_SERVO_DIAL, 500, 2400);
  dialServo.write(a);
  dialDetachAt = millis() + 800;   // ปล่อย SG90 หลังหมุนเสร็จ กันเข็มสั่น
#else
  (void)s;   // ไม่มีหน้าปัด — สถานะดูได้จาก Dashboard
#endif
}

uint8_t gatePercent() { return gatePct; }
bool pumpIsOn() { return pumpOn; }
bool pumpResting() { return (int32_t)(pumpRestUntil - millis()) > 0; }

void pumpSafetyTick() {
  uint32_t now = millis();
#if USE_DIAL_SERVO
  if (dialDetachAt && (int32_t)(now - dialDetachAt) >= 0) { dialServo.detach(); dialDetachAt = 0; }
#endif
  if (pumpOn && now - pumpOnSince > PUMP_MAX_ON_MS) {
    Serial.println("[ACT] ปั๊มทำงานนานเกิน → พักปั๊ม");
    pumpRestUntil = now + PUMP_REST_MS;
    pumpOn = false;
#if USE_PUMP
    writeRelay(PIN_PUMP, false, PUMP_ACTIVE_HIGH);
#endif
    alertPost("ปั๊มทำงานต่อเนื่องนานเกินกำหนด ระบบพักปั๊มชั่วคราว");
  }
}
