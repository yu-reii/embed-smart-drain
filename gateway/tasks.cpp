#include "tasks.h"
#include "espnow_link.h"
#include "camera_ai.h"
#include "actuators.h"
#include "control.h"
#include <Wire.h>
#include <Adafruit_BME280.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include "mbedtls/base64.h"

// ส่งรูปขึ้น Dashboard (@msg/gw/image) ทุกครั้งที่ได้ข้อมูลจาก Node
// Node หลับ (deep sleep) แล้วตื่นมาส่งเป็นรอบ ๆ → ถ่าย + ให้ AI ดู + ส่งรูป ในจังหวะเดียวกัน
#ifndef SEND_IMAGE_ON_PACKET
#define SEND_IMAGE_ON_PACKET 1
#endif
// ปั๊มทำงานเมื่อ AI ยืนยันว่าขยะอุดตัน (clogged ≥ 70% ติดกัน 2 ภาพ) ไม่ว่าน้ำจะสูงแค่ไหน
// และหยุดเมื่อ AI เห็นว่าโล่งติดกัน 2 ภาพ (0 = ปั๊มเฉพาะตอน CRITICAL แบบเดิม)
#ifndef NULL_LEVEL_NO_CMD
#define NULL_LEVEL_NO_CMD 1 // Node ส่ง distance เป็น null (ไม่รู้ระดับน้ำ) → ไม่สั่งวาล์ว/ปั๊มอัตโนมัติ
#endif
#ifndef PUMP_ON_CLOG
#define PUMP_ON_CLOG 1
#endif
#ifndef IMAGE_MIN_INTERVAL_MS
#define IMAGE_MIN_INTERVAL_MS 5000UL // กันส่งรูปถี่เกินตอน Node อยู่ TEST_MODE
#endif

// =====================================================================
//  Task 1 — รับ ESP-NOW, ตรวจ seq/node_id, ส่ง ACK, อ่าน BME280
// =====================================================================
static Adafruit_BME280 bme;
static bool bmeOk = false;
static uint32_t lastBmeMs = 0, lastBmeTry = 0;

static void bmeTick(uint32_t now)
{
  if (!bmeOk)
  {
    if (now - lastBmeTry < 30000 && lastBmeTry)
      return;
    lastBmeTry = now;
    bmeOk = bme.begin(0x76, &Wire) || bme.begin(0x77, &Wire);
    static int lastLog = -1; // พิมพ์เฉพาะตอนผลเปลี่ยน ไม่รก Serial
    if (lastLog != (int)bmeOk)
    {
      lastLog = bmeOk;
      Serial.printf("[BME] %s\n", bmeOk ? "พร้อม" : "ไม่พบ (ตรวจสาย SDA/SCL, address 0x76/0x77) — ระบบทำงานต่อได้ไม่ต้องมี BME280");
    }
    if (!bmeOk)
    {
      envSet(EnvData{false, NAN, NAN, NAN, now});
      return;
    }
  }
  if (now - lastBmeMs < 2000)
    return;
  lastBmeMs = now;
  float p = bme.readPressure() / 100.0f;
  if (isnan(p) || p < 300 || p > 1100)
  {
    bmeOk = false;
    return;
  } // หลุด → init ใหม่รอบหน้า
  envSet(EnvData{true, p, bme.readTemperature(), bme.readHumidity(), now});
}

static const char *seqName(SeqResult r)
{
  switch (r)
  {
  case SeqResult::FIRST:
    return "first";
  case SeqResult::NEW:
    return "new";
  case SeqResult::RESET:
    return "reset";
  case SeqResult::DUPLICATE:
    return "dup";
  }
  return "?";
}

// ---------- ตัดสินใจสั่งวาล์ว + ปั๊มที่ Node (VALVE_AT_NODE) ----------
// ทำใน Task 1 ทันทีที่ได้แพ็กเก็ต เพื่อให้คำสั่งไปกับ ACK รอบนี้เลย
// (Node หลับ 5 นาที ถ้ารอ Task 2 ก่อน คำสั่งจะไปถึงช้าไปหนึ่งรอบ)
static volatile uint8_t gState = 0; // Task 2 อัปเดต
static volatile bool gManual = false;
static volatile bool gClogged = false; // Task 2 อัปเดต: AI ยืนยันว่าอุดตันอยู่

static void actuatorDecide(const NodeReading &r)
{
#if VALVE_AT_NODE
  if (strcmp(r.nodeId, CONTROL_NODE_ID) != 0)
    return;
  noteNodeValve(r.valve);
  if (nodeCmdOnAck(r.cmdAck))
  { // Node บอกว่าทำคำสั่งไหนแล้ว → แจ้งหน้าเว็บ
    char ev[112];
    snprintf(ev, sizeof(ev), "{\"type\":\"cmd_done\",\"cmd_id\":%ld,\"valve\":%d,\"pump\":%d}",
             (long)r.cmdAck, (int)r.valve, (int)r.pump);
    cloudPost("@msg/gw/event", ev, true);
  }
  if (nodeCmdPending(nullptr, nullptr, nullptr))
    return; // ยังรอ ack อยู่ → ส่งคำสั่งเดิมซ้ำ
  static bool manualNoted = false;
  if (gManual)
  { // โหมด manual: ส่งเฉพาะคำสั่งที่คนสั่ง ไม่ตัดสินใจเอง
    if (!manualNoted)
    {
      manualNoted = true;
      Serial.println("[CMD] อยู่โหมด manual → ไม่สั่งวาล์ว/ปั๊มอัตโนมัติ (พิมพ์ auto เพื่อกลับ)");
    }
    return;
  }
  manualNoted = false;

#if NULL_LEVEL_NO_CMD
  // ไม่รู้ระดับน้ำ (ultrasonic อ่านไม่ได้) → ไม่ออกคำสั่งใหม่ ทั้งวาล์วและปั๊ม
  // วาล์ว/ปั๊มที่เปิดอยู่จะปิดเองเมื่อครบเวลาที่สั่งไว้ (10/30 วิ) เพราะไม่มีการต่ออายุ
  // คำสั่งจากคน (manual) ยังส่งได้ตามปกติ
  static bool nullNoted = false;
  if (isnan(r.levelCm))
  {
    if (!nullNoted)
    {
      nullNoted = true;
      Serial.println("[CMD] ระดับน้ำเป็น null → ไม่สั่งวาล์ว/ปั๊มอัตโนมัติ จนกว่าเซนเซอร์จะอ่านได้");
    }
    return;
  }
  if (nullNoted)
  {
    nullNoted = false;
    Serial.println("[CMD] เซนเซอร์ระดับน้ำกลับมาแล้ว → ตัดสินใจอัตโนมัติตามปกติ");
  }
#endif

  SysState st = (SysState)gState;
  // วาล์ว: น้ำสูง / WATCH / CRITICAL
  bool levelHigh = !isnan(r.levelCm) &&
                   r.levelCm >= (VALVE_OPEN_AT_WATCH ? LEVEL_WATCH_CM : LEVEL_HIGH_CM);
  bool stateWants = VALVE_OPEN_AT_WATCH ? st != SysState::NORMAL : st == SysState::CRITICAL;
  bool wantValve = stateWants || levelHigh || r.waterHigh == 1;
  // ปั๊ม: เฉพาะ CRITICAL (น้ำสูง + ขยะอุดตัน)
  bool wantPump = st == SysState::CRITICAL || (PUMP_ON_CLOG && gClogged);

  // เปิดค้างต่อเนื่องตราบที่ยังต้องการ (ไม่ให้เปิด 10 วิ → ดับ → เปิดใหม่ เป็นจังหวะ):
  //   ยังปิดอยู่                               → สั่งเปิด
  //   เปิดอยู่ แต่จะหมดเวลาก่อน Node ส่งรอบหน้า   → สั่งต่อเวลา (Node เริ่มนับใหม่)
  //   ไม่ต้องการแล้ว แต่ยังเปิดอยู่                → สั่งปิด (0) ครั้งเดียว
  static uint32_t lastValveCmdMs = 0, lastPumpCmdMs = 0, lastPktMs = 0;
  static bool valveStopSent = false, pumpStopSent = false, valveWarned = false, pumpWarned = false;
  uint32_t now = millis();
  uint32_t gap = lastPktMs ? now - lastPktMs : 0; // Node ส่งห่างกันกี่ ms (ใช้คาดว่ารอบหน้าจะมาเมื่อไหร่)
  lastPktMs = now;
  auto expiresBeforeNext = [&](uint32_t lastCmd, int16_t sec)
  {
    return (now - lastCmd) + gap + gap / 4 >= (uint32_t)sec * 1000UL;
  };

  int16_t wantValveS = st == SysState::CRITICAL ? VALVE_OPEN_S_CRIT : VALVE_OPEN_S;
  int16_t valveS = -1, pumpS = -1;
  if (wantValve)
  {
    if (r.valve != 1 || expiresBeforeNext(lastValveCmdMs, wantValveS))
      valveS = wantValveS;
  }
  else if (r.valve == 1)
  {
    if (!valveStopSent)
      valveS = 0;
    else if (!valveWarned)
    {
      valveWarned = true;
      Serial.println("[CMD] คำเตือน: สั่งปิดวาล์วแล้ว แต่ Node ยังรายงาน valve=1 → ตรวจโค้ด Node");
    }
  }
  if (wantPump)
  {
    if (r.pump != 1 || expiresBeforeNext(lastPumpCmdMs, PUMP_ON_S_CRIT))
      pumpS = PUMP_ON_S_CRIT;
  }
  else if (r.pump == 1)
  {
    if (!pumpStopSent)
      pumpS = 0;
    else if (!pumpWarned)
    {
      pumpWarned = true;
      Serial.println("[CMD] คำเตือน: สั่งหยุดปั๊มแล้ว แต่ Node ยังรายงาน pump=1 → ตรวจโค้ด Node");
    }
  }
  if (valveS < 0 && pumpS < 0)
    return;
  if (valveS >= 0)
  {
    lastValveCmdMs = now;
    valveStopSent = valveS == 0;
    valveWarned = false;
  }
  if (pumpS >= 0)
  {
    lastPumpCmdMs = now;
    pumpStopSent = pumpS == 0;
    pumpWarned = false;
  }
  nodeCmdIssue(valveS, pumpS);
#else
  (void)r;
#endif
}

static void handleRaw(const RawPacket &p)
{
  NodeReading r;
  char err[48];
  if (!parseNodePacket(p, r, err, sizeof(err)))
  {
    Serial.printf("[NOW] ทิ้งแพ็กเก็ต (%s): %s\n", err, p.data);
    return;
  }
  SeqResult sr = updateSeqStats(r, p.mac);
  Serial.printf("[NOW] รับ %s seq=%lu level=%.1f water_high=%d valve=%d pump=%d ack=%ld light=%d\n", r.nodeId,
                (unsigned long)r.seq, r.levelCm, r.waterHigh, r.valve, r.pump, (long)r.cmdAck,
                r.lightBright >= 0 ? r.lightBright : r.light);
  if (strcmp(r.nodeId, CONTROL_NODE_ID) == 0)
    cameraNoteNodeLight(r.light, r.lightBright);
  actuatorDecide(r);
  sendAck(p.mac, r, sr); // ACK ทุกครั้ง แม้ซ้ำ (Node อาจไม่ได้ ACK รอบก่อน)
  if (sr == SeqResult::DUPLICATE)
    return;

  if (xQueueSend(qReading, &r, 0) != pdTRUE)
    Serial.println("[NOW] คิว reading เต็ม");

  // ส่งข้อมูลดิบขึ้น MQTT แยก topic ตาม node_id: เอา JSON เดิมของ Node แล้วต่อท้ายข้อมูลจาก Gateway
  char topic[48];
  snprintf(topic, sizeof(topic), "@msg/raw/%s", r.nodeId);
  int end = p.len;
  while (end > 0 && p.data[end - 1] != '}')
    end--;
  if (end <= 1)
    return;
  static char payload[512];
  snprintf(payload, sizeof(payload), "%.*s,\"gw_rssi\":%d,\"gw_ts\":%llu,\"seq_status\":\"%s\"}",
           end - 1, p.data, r.rssi, (unsigned long long)epochMs(), seqName(sr));
  cloudPost(topic, payload, true);
}

void sensorTask(void *)
{
  wdtAddThisTask();
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  RawPacket p;
  for (;;)
  {
    wdtFeed();
    if (xQueueReceive(qRaw, &p, pdMS_TO_TICKS(200)) == pdTRUE)
      handleRaw(p);
    bmeTick(millis());
  }
}

// =====================================================================
//  Task 2 — AI + state machine + actuators
// =====================================================================
static Controller ctrl;
static Preferences prefs;
static CtrlMode mode = CtrlMode::AUTO;
static uint32_t manualSince = 0;
static uint32_t manualHoldMs = MANUAL_TIMEOUT_MS; // อยู่โหมด manual นานเท่าไหร่ก่อนกลับ auto เอง
static uint8_t manGate = 0;
static bool manPump = false;

static NodeReading last = {};
static bool haveLast = false;
static AiResult lastAi = {};
static uint32_t lastStatusMs = 0, lastCritAlertMs = 0;
static uint32_t fakeSeq = 0;

static uint8_t prevGate = 0;
static uint32_t gateOpenedMs = 0;
static int lowFlowCount = 0;
static bool flowAlerted = false, timeoutAlerted = false;
static uint32_t boots = 0;

SysState persistedState()
{
  prefs.begin("gw", true);
  uint8_t s = prefs.getUChar("state", 0);
  prefs.end();
  return s <= 2 ? (SysState)s : SysState::NORMAL;
}

uint32_t bootCount() { return boots; }

static void persistState(SysState s)
{
  prefs.begin("gw", false);
  prefs.putUChar("state", (uint8_t)s); // เขียนเฉพาะตอนเปลี่ยนสถานะ → ไม่เปลือง flash
  prefs.end();
}

void controlRestoreAtBoot()
{
  prefs.begin("gw", false);
  boots = prefs.getULong("boots", 0) + 1;
  prefs.putULong("boots", boots);
  prefs.end();
  SysState s = persistedState();
  ctrl.restore(s, millis());
  // ไฟดับตอนวิกฤต → บูตกลับมาให้ประตู/ปั๊มอยู่สถานะเดิมทันที ไม่รอข้อมูลใหม่
  setGatePercent(Controller::gateFor(s));
  prevGate = gatePercent();
  if (prevGate)
    gateOpenedMs = millis();
  setPump(Controller::pumpFor(s));
  setDial(s);
  setAckStatus(s, gatePercent());
  Serial.printf("[CTL] บูตครั้งที่ %u กู้คืนสถานะ %s\n", (unsigned)boots, stateName(s));
}

static void postEvent(const char *type, const char *detail)
{
  JsonDocument d;
  d["type"] = type;
  d["detail"] = detail;
  d["state"] = stateName(ctrl.state());
  if (timeValid())
    d["ts"] = epochMs();
  char buf[256];
  serializeJson(d, buf, sizeof(buf));
  cloudPost("@msg/gw/event", buf, true);
}

static void onStateChange(SysState from, const CtrlOutput &o)
{
  Serial.printf("[CTL] %s → %s (%s)\n", stateName(from), stateName(o.state), o.reason);
  setDial(o.state);
  persistState(o.state);
  char detail[96];
  snprintf(detail, sizeof(detail), "%s->%s %s", stateName(from), stateName(o.state), o.reason);
  postEvent("state_change", detail);

  char text[400];
  uint32_t now = millis();
  if (o.state == SysState::CRITICAL)
  {
    if (lastCritAlertMs == 0 || now - lastCritAlertMs > ALERT_COOLDOWN_MS)
    {
      lastCritAlertMs = now;
      snprintf(text, sizeof(text),
               "🔴 วิกฤต: น้ำสูง %.1f cm และตะแกรงอุดตัน %.0f%% — สั่งเปิดวาล์วระบาย + ปั๊มแล้ว กรุณาส่งคนไปเก็บขยะ",
               last.levelCm, lastAi.clogProb * 100);
      size_t len = 0;
      uint8_t *jpg = cameraCaptureJpeg(&len);
      alertPost(text, jpg, len, true);
    }
  }
  else if (o.state == SysState::WATCH && from == SysState::NORMAL)
  {
    snprintf(text, sizeof(text), "🟡 เฝ้าระวัง: %s (ระดับน้ำ %.1f cm) เปิดวาล์วระบาย",
             o.reason, haveLast ? last.levelCm : NAN);
    alertPost(text);
  }
  else if (from == SysState::CRITICAL)
  {
    snprintf(text, sizeof(text), "🟢 คลี่คลาย: %s → %s (%s)", stateName(from), stateName(o.state), o.reason);
    alertPost(text);
  }
}

static bool handleCommand(const Command &c)
{
  uint32_t now = millis();
  switch (c.type)
  {
  case Command::SET_MODE:
    mode = c.value > 0.5f ? CtrlMode::MANUAL : CtrlMode::AUTO;
    manualSince = now;
    manualHoldMs = MANUAL_TIMEOUT_MS;
    manGate = gatePercent();
    manPump = pumpIsOn();
    postEvent("mode", mode == CtrlMode::MANUAL ? "manual" : "auto");
    break;
  case Command::SET_GATE:
    mode = CtrlMode::MANUAL;
    manualSince = now;
    manualHoldMs = MANUAL_TIMEOUT_MS;
    manGate = c.value >= 75 ? 100 : c.value >= 25 ? 50
                                                  : 0;
    manPump = pumpIsOn();
    postEvent("manual_gate", String(manGate).c_str());
    break;
  case Command::SET_VALVE:
  {
    // จากหน้าเว็บ/Serial: value = จำนวนวินาทีที่ให้เปิด (0 = ปิด)
    mode = CtrlMode::MANUAL;
    manualSince = now;
    uint16_t sec = (uint16_t)c.value;
    // สั่งเปิด N วินาที → ครบเวลาแล้วกลับ auto (+10 วิเผื่อ Node ตื่นช้า), สั่งปิด → ค้าง manual ตาม MANUAL_TIMEOUT_MS
    manualHoldMs = sec > 0 ? sec * 1000UL + 10000UL : MANUAL_TIMEOUT_MS;
    manGate = sec > 0 ? 100 : 0;
    manPump = pumpIsOn();
    char d[48];
#if VALVE_AT_NODE
    gManual = true;                      // กันไม่ให้ Task 1 ตัดสินใจทับคำสั่งนี้
    uint32_t id = nodeCmdIssue(sec, -1); // สั่งเฉพาะวาล์ว ปั๊มคงเดิม (รอส่งไปกับ ACK ตอน Node ตื่น)
    snprintf(d, sizeof(d), "cmd_id=%lu open_s=%u", (unsigned long)id, (unsigned)sec);
#else
    snprintf(d, sizeof(d), "open_s=%u", (unsigned)sec);
#endif
    postEvent("valve_cmd", d);
    break;
  }
  case Command::SET_PUMP:
  {
    // value = จำนวนวินาทีที่ให้ปั๊มทำงาน (0 = หยุด)
    mode = CtrlMode::MANUAL;
    manualSince = now;
    manGate = gatePercent();
    manPump = c.value > 0.5f;
    manualHoldMs = c.value > 0.5f ? (uint32_t)c.value * 1000UL + 10000UL : MANUAL_TIMEOUT_MS;
    char d[48];
#if VALVE_AT_NODE
    gManual = true;
    uint32_t id = nodeCmdIssue(-1, (int16_t)c.value); // สั่งเฉพาะปั๊ม วาล์วคงเดิม
    snprintf(d, sizeof(d), "cmd_id=%lu pump_s=%d", (unsigned long)id, (int)c.value);
#else
    snprintf(d, sizeof(d), "%s", manPump ? "on" : "off");
#endif
    postEvent("pump_cmd", d);
    break;
  }
  case Command::ESTOP:
    mode = CtrlMode::MANUAL;
    manualSince = now;
    manualHoldMs = MANUAL_TIMEOUT_MS;
    manGate = gatePercent(); // ค้างประตูไว้ตำแหน่งเดิม
    manPump = false;
#if VALVE_AT_NODE
    gManual = true;
    nodeCmdIssue(-1, 0); // หยุดปั๊มที่ Node
#endif
    postEvent("estop", "pump off, gate hold");
    break;
  case Command::PHOTO:
  {
    size_t len = 0;
    uint8_t *jpg = cameraCaptureJpeg(&len);
    alertPost("📷 ภาพตะแกรงตามคำขอ", jpg, len, false);
    break;
  }
  case Command::SIM_CLOG:
    aiSetSimulatedClog(c.value);
    Serial.printf("[CTL] sim clog = %.2f\n", c.value);
    break;
  case Command::FAKE_READING:
    last = c.fake;
    last.seq = ++fakeSeq;
    last.rxMs = now;
    haveLast = true;
    return true;
  }
  return false;
}

static void applyOutputs(uint32_t now)
{
  if (mode == CtrlMode::MANUAL && now - manualSince > manualHoldMs)
  {
    Serial.println("[CTL] หมดเวลาโหมด manual → กลับ auto");
    mode = CtrlMode::AUTO;
    postEvent("mode", "auto (manual timeout)");
  }
  SysState s = ctrl.state();
  uint8_t g = mode == CtrlMode::AUTO ? Controller::gateFor(s) : manGate;
  bool p = mode == CtrlMode::AUTO ? Controller::pumpFor(s) : manPump;
  if (g != gatePercent())
    setGatePercent(g);
  if (p != pumpIsOn())
    setPump(p);
  setAckStatus(s, gatePercent());
  gState = (uint8_t)s;
  gManual = mode == CtrlMode::MANUAL;

  if (gatePercent() != prevGate)
  { // ประตูเพิ่งขยับ → เริ่มนับเวลาตรวจ flow ใหม่
    if (gatePercent() > prevGate)
      gateOpenedMs = now;
    prevGate = gatePercent();
    lowFlowCount = 0;
    flowAlerted = false;
  }
}

// Closed-loop: เปิดประตูแล้ว น้ำไหลจริงไหม
static void flowCheck(bool gotReading, uint32_t now)
{
  if (!gotReading || !valveIsOpen() || now - gateOpenedMs < FLOW_CHECK_DELAY_MS)
    return;
  lowFlowCount = last.flowLpm < FLOW_MIN_LPM ? lowFlowCount + 1 : 0;
  if (lowFlowCount >= FLOW_FAIL_PACKETS && !flowAlerted)
  {
    flowAlerted = true;
    char text[400];
    snprintf(text, sizeof(text),
             "⚠️ เปิดวาล์ว/ประตูระบาย (%u%%) แล้วแต่น้ำไหลแค่ %.2f L/min — อาจมีสิ่งกีดขวางหรือวาล์วไม่ทำงาน",
             gatePercent(), last.flowLpm);
    size_t len = 0;
    uint8_t *jpg = cameraCaptureJpeg(&len);
    alertPost(text, jpg, len, true);
    postEvent("flow_check_failed", text);
  }
}

static void publishStatus(uint32_t now, bool timeout)
{
  EnvData e = envGet();
  JsonDocument d;
  JsonObject data = d["data"].to<JsonObject>();
  data["state"] = stateName(ctrl.state());
  data["state_n"] = (int)ctrl.state();
  data["mode"] = mode == CtrlMode::AUTO ? "auto" : "manual";
  data["gate"] = gatePercent();
  data["valve"] = valveIsOpen() ? 1 : 0;
#if VALVE_AT_NODE
  if (haveLast && last.pump >= 0)
    data["pump"] = last.pump; // สถานะจริงที่ Node รายงาน
#elif USE_PUMP
  data["pump"] = pumpIsOn() ? 1 : 0;
#endif
#if VALVE_AT_NODE
  data["cmd_id"] = nodeCmdLastId();
  data["cmd_wait"] = nodeCmdPending(nullptr, nullptr, nullptr) ? 1 : 0;
  if (haveLast && last.waterHigh >= 0)
    data["water_high"] = last.waterHigh;
#endif
  data["clog"] = serialized(String(lastAi.clogProb, 2));
  data["ai_label"] = lastAi.topLabel;
  data["ai_ms"] = lastAi.inferMs;
  if (cameraLastBrightness() >= 0)
    data["cam_light"] = cameraLastBrightness(); // ความสว่างภาพจากกล้อง 0–255
  data["flash"] = cameraLastFlashUsed() ? 1 : 0;
  data["clogged"] = gClogged ? 1 : 0; // AI ยืนยันว่าอุดตัน (ปั๊มทำงานแม้น้ำยังไม่สูง)
  if (haveLast)
  {
    if (!isnan(last.levelCm))
      data["level"] = serialized(String(last.levelCm, 1));
    else
      data["level_err"] = 1; // Node ส่งมาแต่ไม่มีระดับน้ำ (เซนเซอร์อ่านไม่ได้)
    data["flow"] = serialized(String(last.flowLpm, 2));
    data["rain"] = last.rain;
    if (last.distanceCm >= 0)
      data["dist"] = serialized(String(last.distanceCm, 1));
    if (last.rainRaw >= 0)
      data["rain_raw"] = last.rainRaw;
    if (last.totalLiters >= 0)
      data["total_l"] = serialized(String(last.totalLiters, 2));
    data["node_age_s"] = (now - last.rxMs) / 1000;
  }
  data["node_timeout"] = timeout ? 1 : 0;
  if (e.ok)
  {
    data["p_hpa"] = serialized(String(e.pressureHpa, 1));
    data["t_c"] = serialized(String(e.tempC, 1));
    data["h_pct"] = serialized(String(e.humPct, 0));
  }
  if (NodeStats *s = nodeStats(CONTROL_NODE_ID))
    data["pdr"] = serialized(String(s->pdr() * 100.0f, 1));
  data["uptime_s"] = now / 1000;
  data["boots"] = boots;
  if (timeValid())
    d["timestamp"] = epochMs(); // ส่งย้อนหลังแล้ว NETPIE ลงเวลาถูก
  char buf[640];
  serializeJson(d, buf, sizeof(buf));
  cloudPost("@shadow/data/update", buf, true);
  cloudPost("@msg/gw/status", buf, false); // ให้ Device อื่นในกลุ่มเดียวกัน (หน้าเว็บ) subscribe ได้
}

// รวมรูป + ผลประกอบเป็น JSON แล้วฝาก Task 3 ส่ง (รูปเป็น base64 ให้หน้าเว็บใส่ <img src="data:image/jpeg;base64,...">)
static void sendImage(uint8_t *jpg, size_t jpgLen, const NodeReading &r, const AiResult &ai, SysState st)
{
  size_t b64Len = 0;
  mbedtls_base64_encode(nullptr, 0, &b64Len, jpg, jpgLen); // หาขนาดก่อน
  char head[256];
  int h = snprintf(head, sizeof(head),
                   "{\"node_id\":\"%s\",\"seq\":%lu,\"ts\":%llu,\"state\":\"%s\",\"ai_label\":\"%s\","
                   "\"clog\":%.2f,\"flash\":%d,\"bytes\":%u,\"jpg\":\"",
                   r.nodeId, (unsigned long)r.seq, (unsigned long long)epochMs(), stateName(st), ai.topLabel,
                   ai.clogProb, cameraLastFlashUsed() ? 1 : 0, (unsigned)jpgLen);
  size_t total = h + b64Len + 2;
  char *buf = (char *)ps_malloc(total + 1);
  if (!buf)
  {
    Serial.println("[IMG] PSRAM ไม่พอ ข้ามรูปนี้");
    return;
  }
  memcpy(buf, head, h);
  size_t out = 0;
  if (mbedtls_base64_encode((unsigned char *)buf + h, b64Len, &out, jpg, jpgLen) != 0)
  {
    free(buf);
    return;
  }
  memcpy(buf + h + out, "\"}", 2);
  buf[h + out + 2] = '\0';
  imagePost(buf, h + out + 2); // Task 3 ส่งแล้ว free เอง
}

void controlTask(void *)
{
  wdtAddThisTask();
  Command c;
  for (;;)
  {
    wdtFeed();
    bool gotReading = false;
    NodeReading r;
    bool realReading = false; // ข้อมูลจริงจาก Node (ไม่ใช่ fake) → ถ่ายรูปส่ง Dashboard
    if (xQueueReceive(qReading, &r, pdMS_TO_TICKS(500)) == pdTRUE &&
        strcmp(r.nodeId, CONTROL_NODE_ID) == 0)
    {
      last = r;
      haveLast = true;
      gotReading = true;
      realReading = true;
    }
    while (xQueueReceive(qCmd, &c, 0) == pdTRUE)
      gotReading |= handleCommand(c);

    uint32_t now = millis();
    bool timeout = haveLast ? (now - last.rxMs > NODE_TIMEOUT_MS) : (now > NODE_TIMEOUT_MS);
    if (timeout && !timeoutAlerted)
    {
      timeoutAlerted = true;
      alertPost(VALVE_AT_NODE ? "⚠️ ไม่ได้รับข้อมูลจาก Node — สั่งวาล์วไม่ได้ กรุณาตรวจ Node" : "⚠️ ไม่ได้รับข้อมูลจาก Node — ระบบเข้าโหมด fail-safe เปิดวาล์วระบายไว้ก่อน", nullptr, 0, true);
      postEvent("node_timeout", CONTROL_NODE_ID);
    }
    else if (!timeout)
    {
      timeoutAlerted = false;
    }

    CtrlInputs in = {};
    in.nowMs = now;
    in.levelValid = haveLast && !timeout && !isnan(last.levelCm);
    in.nodeTimeout = timeout;
    in.levelCm = haveLast ? last.levelCm : NAN;
    static uint32_t lastImageMs = 0;
    bool wantImage = SEND_IMAGE_ON_PACKET && realReading &&
                     (lastImageMs == 0 || now - lastImageMs >= IMAGE_MIN_INTERVAL_MS);
    if (wantImage || ctrl.wantAi(now, in.levelValid, in.levelCm))
    {
      uint8_t *jpg = nullptr;
      size_t jpgLen = 0;
      lastAi = aiCaptureAndClassify(wantImage ? &jpg : nullptr, &jpgLen); // ภาพเดียวกับที่ AI ดู
      ctrl.noteAiRun(now);
      if (lastAi.ok)
      {
        in.aiRan = true;
        in.clogProb = lastAi.clogProb;
      }
      if (jpg)
      {
        lastImageMs = now;
        sendImage(jpg, jpgLen, last, lastAi, ctrl.state());
        free(jpg);
      }
      wdtFeed();
    }

    SysState before = ctrl.state();
    CtrlOutput o = ctrl.step(in);
    if (o.changed)
      onStateChange(before, o);

    // สถานะ "ขยะอุดตัน" แยกจากระดับน้ำ: ตั้งเมื่อเห็น clogged 2 ภาพติด, ล้างเมื่อเห็นโล่ง 2 ภาพติด
    if (in.aiRan)
    {
      bool was = gClogged;
      if (ctrl.clogStreak() >= AI_CONFIRM_FRAMES)
        gClogged = true;
      else if (ctrl.clearStreak() >= AI_CONFIRM_FRAMES)
        gClogged = false;
      if (gClogged != was)
      {
        Serial.printf("[CTL] AI ยืนยันว่า%s%s\n", gClogged ? "ขยะอุดตัน" : "ท่อโล่งแล้ว",
                      PUMP_ON_CLOG ? (gClogged ? " → สั่งปั๊ม" : " → หยุดปั๊ม") : "");
        postEvent(gClogged ? "clogged" : "clog_cleared", gClogged ? "pump on" : "pump off");
        if (gClogged && ctrl.state() != SysState::CRITICAL)
        { // CRITICAL มีแจ้งเตือนของตัวเองอยู่แล้ว
          char text[200];
          snprintf(text, sizeof(text), "🟠 ขยะอุดตันปากท่อ %.0f%% (น้ำ %.1f cm) — สั่งเปิดปั๊มแล้ว",
                   lastAi.clogProb * 100, haveLast ? last.levelCm : NAN);
          size_t len = 0;
          uint8_t *jpg = cameraCaptureJpeg(&len);
          alertPost(text, jpg, len, false);
        }
      }
    }

    applyOutputs(now);
    flowCheck(gotReading, now);
    pumpSafetyTick();

    if (gotReading || o.changed || now - lastStatusMs >= STATUS_PERIOD_MS)
    {
      lastStatusMs = now;
      publishStatus(now, timeout);
    }
  }
}
