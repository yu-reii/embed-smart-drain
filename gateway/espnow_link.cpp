// ESP-NOW: รับแพ็กเก็ต, ตรวจ seq/node_id, ส่ง ACK, นับ PDR
#include "espnow_link.h"
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <ArduinoJson.h>
#include <Preferences.h>

static const char* kAllowed[] = ALLOWED_NODES;
static const size_t kNodeCount = sizeof(kAllowed) / sizeof(kAllowed[0]);
static NodeStats stats[kNodeCount];
static volatile uint32_t drops = 0;
static volatile uint8_t ackState = 0, ackGate = 0;

// อยู่นอก header โดยตั้งใจ: GCC xtensa 13.2 มี bug (ICE) ตอน inline ฟังก์ชันนี้
__attribute__((noinline)) float NodeStats::pdr() const {
  uint32_t expected = received + lost;
  if (expected == 0) return 0.0f;
  return (float)received / (float)expected;
}

uint32_t rawQueueDrops() { return drops; }
size_t nodeCount() { return kNodeCount; }
NodeStats* nodeAt(size_t i) { return i < kNodeCount ? &stats[i] : nullptr; }
void setAckStatus(SysState s, uint8_t g) { ackState = (uint8_t)s; ackGate = g; }

NodeStats* nodeStats(const char* id) {
  for (size_t i = 0; i < kNodeCount; i++)
    if (strcmp(stats[i].id, id) == 0) return &stats[i];
  return nullptr;
}

// callback ทำงานใน WiFi task — ทำให้สั้นที่สุด: copy แล้วโยนเข้าคิว
#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void onRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  const uint8_t* mac = info->src_addr;
  int8_t rssi = info->rx_ctrl ? info->rx_ctrl->rssi : 0;
#else
static void onRecv(const uint8_t* mac, const uint8_t* data, int len) {
  int8_t rssi = 0;
#endif
  if (len <= 0 || len > 250) return;
  RawPacket p;
  memcpy(p.mac, mac, 6);
  p.rssi = rssi;
  p.len = len;
  memcpy(p.data, data, len);
  p.data[len] = '\0';
  p.rxMs = millis();
  if (xQueueSend(qRaw, &p, 0) != pdTRUE) drops++;
}

bool espnowInit() {
  nodeCmdInit();
  for (size_t i = 0; i < kNodeCount; i++) {
    memset(&stats[i], 0, sizeof(NodeStats));
    strlcpy(stats[i].id, kAllowed[i], sizeof(stats[i].id));
  }
  // WiFi ต้องอยู่โหมด STA แล้ว (เรียก WiFi.mode ก่อน)
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) {
    Serial.println("[NOW] esp_now_init ล้มเหลว");
    return false;
  }
  esp_now_register_recv_cb(onRecv);
  Serial.printf("[NOW] พร้อม  MAC Gateway = %s  channel = %d\n",
                WiFi.macAddress().c_str(), ESPNOW_CHANNEL);
  return true;
}

void noteInvalid(const char* nodeId) {
  NodeStats* s = nodeId ? nodeStats(nodeId) : nullptr;
  if (s) s->invalid++;
}

bool parseNodePacket(const RawPacket& p, NodeReading& out, char* err, size_t errLen) {
  JsonDocument doc;
  DeserializationError e = deserializeJson(doc, p.data, p.len);
  if (e) { snprintf(err, errLen, "json:%s", e.c_str()); return false; }

  const char* id = doc["node_id"] | (doc["node"] | "");   // รับได้ทั้ง "node_id" และ "node"
  if (!id[0]) { strlcpy(err, "no node_id", errLen); return false; }
  if (!nodeStats(id)) { snprintf(err, errLen, "unknown node %s", id); return false; }
  if (!doc["seq"].is<uint32_t>()) { strlcpy(err, "no seq", errLen); noteInvalid(id); return false; }

  memset(&out, 0, sizeof(out));
  strlcpy(out.nodeId, id, sizeof(out.nodeId));
  out.seq     = doc["seq"].as<uint32_t>();
  out.flowLpm     = doc["flow_lpm"] | 0.0f;
  out.batV        = doc["bat_v"] | -1.0f;
  out.distanceCm  = doc["distance_cm"] | -1.0f;
  out.rainRaw     = doc["rain_raw"] | -1;
  out.totalLiters = doc["total_liters"] | -1.0f;

  // ช่องสำหรับ Node ที่สั่งรีเลย์วาล์วเอง (ไม่ส่งมา = -1)
  JsonVariantConst wh = doc["water_high"];
  out.waterHigh = wh.isNull() ? -1 : wh.is<bool>() ? (wh.as<bool>() ? 1 : 0) : (wh.as<int>() ? 1 : 0);
  JsonVariantConst vv = doc["valve"];
  out.valve = vv.isNull() ? -1 : vv.is<bool>() ? (vv.as<bool>() ? 1 : 0) : (vv.as<int>() ? 1 : 0);
  JsonVariantConst pv = doc["pump"];
  out.pump = pv.isNull() ? -1 : pv.is<bool>() ? (pv.as<bool>() ? 1 : 0) : (pv.as<int>() ? 1 : 0);
  out.cmdAck = doc["ack"].is<long>() ? (int32_t)doc["ack"].as<long>() : -1;
  JsonVariantConst lv = doc["light"];
  out.light = -1;
  out.lightBright = -1;
  // Node ส่งแบบ true/false หรือ 1/0 → 1 = มีแสง (สว่าง), 0 = มืด
  // ถ้าส่งเป็นค่าดิบ ADC (2–4095) → ใช้เกณฑ์ของคำสั่ง flash node
  if (lv.is<bool>()) out.lightBright = lv.as<bool>() ? 1 : 0;
  else if (lv.is<int>()) {
    int v = lv.as<int>();
    if (v == 0 || v == 1) out.lightBright = v;
    else out.light = constrain(v, 0, 4095);
  }

  // rain รับได้ทั้ง 1/0 และ true/false
  JsonVariantConst rv = doc["rain"];
  out.rain = rv.is<bool>() ? (rv.as<bool>() ? 1 : 0) : (rv | 0);

  // level_cm = ความสูงน้ำ (ค่าหลักที่ใช้ตัดสินใจ)
  if (doc["level_cm"].is<float>()) {
    out.levelCm = doc["level_cm"].as<float>();
  } else if (NODE_MOUNT_HEIGHT_CM > 0 && out.distanceCm >= 0) {
    out.levelCm = max(0.0f, NODE_MOUNT_HEIGHT_CM - out.distanceCm);   // สำรอง: คำนวณจาก distance_cm
  } else {
    out.levelCm = NAN;
  }
  out.rssi    = p.rssi;
  out.rxMs    = p.rxMs;

  // กันค่าเพี้ยนจากเซนเซอร์ (ultrasonic อ่านพลาดบ่อย)
  // ไม่มีระดับน้ำ (เช่น distance_cm = null เพราะ ultrasonic อ่านไม่ได้) → ยังรับแพ็กเก็ต
  // ตอบ ACK / นับ PDR / ส่งขึ้น cloud ได้ตามปกติ แค่ State Machine จะไม่ใช้ระดับน้ำรอบนี้
  if (!isnan(out.levelCm) && (out.levelCm < -5 || out.levelCm > 300)) {
    Serial.printf("[NOW] %s ระดับน้ำผิดปกติ (%.1f cm) ไม่ใช้ค่านี้\n", id, out.levelCm);
    out.levelCm = NAN;
  }
  if (out.flowLpm < 0 || out.flowLpm > 100) out.flowLpm = 0;
  return true;
}

SeqResult updateSeqStats(const NodeReading& r, const uint8_t mac[6]) {
  NodeStats* s = nodeStats(r.nodeId);
  s->lastRxMs = r.rxMs;
  s->lastRssi = r.rssi;

  if (!s->seen) {
    s->seen = true;
    memcpy(s->mac, mac, 6);
    s->lastSeq = r.seq;
    s->received = 1;
    return SeqResult::FIRST;
  }
  if (memcmp(s->mac, mac, 6) != 0) {
    Serial.printf("[NOW] คำเตือน: %s เปลี่ยน MAC (เปลี่ยนบอร์ด?)\n", r.nodeId);
    memcpy(s->mac, mac, 6);
  }
  if (r.seq > s->lastSeq) {
    s->lost += r.seq - s->lastSeq - 1;
    s->lastSeq = r.seq;
    s->received++;
    return SeqResult::NEW;
  }
  if (r.seq != s->lastSeq && (s->lastSeq - r.seq > SEQ_RESET_GAP || r.seq <= 1)) {
    // seq ถอยกลับไปมาก = Node รีบูต/ไฟดับ → เริ่มนับใหม่ ไม่นับเป็น lost
    s->resets++;
    s->lastSeq = r.seq;
    s->received++;
    return SeqResult::RESET;
  }
  s->duplicates++;   // Node ส่งซ้ำเพราะไม่ได้ ACK หรือแพ็กเก็ตมาช้า
  return SeqResult::DUPLICATE;
}

static bool ensurePeer(const uint8_t mac[6]) {
  if (esp_now_is_peer_exist(mac)) return true;
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, mac, 6);
  peer.channel = 0;              // 0 = ใช้ channel ปัจจุบัน
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  return esp_now_add_peer(&peer) == ESP_OK;
}

// ---------- คำสั่งที่ Gateway ส่งให้ Node (Node เป็นคนสั่งรีเลย์) ----------
static SemaphoreHandle_t cmdLock = nullptr;
static Preferences cmdPrefs;
static uint32_t cmdLastId = 0;     // cmd_id ล่าสุดที่ออก (เก็บใน flash: รีบูตแล้วไม่วนกลับไปเลขเดิม)
static bool     cmdActive = false; // ยังรอ Node ตอบ ack
static int16_t  cmdValveS = -1;    // วินาทีที่ให้เปิดวาล์ว (-1 = ไม่สั่งวาล์ว ไม่ใส่ช่องนี้)
static int16_t  cmdPumpS = -1;     // วินาทีที่ให้เปิดปั๊ม  (-1 = ไม่สั่งปั๊ม)
static uint32_t cmdMs = 0;
static uint32_t cmdDoneId = 0;

void nodeCmdInit() {
  cmdLock = xSemaphoreCreateMutex();
  cmdPrefs.begin("cmd", false);
  cmdLastId = cmdPrefs.getULong("id", 0);
}

uint32_t nodeCmdIssue(int16_t valveS, int16_t pumpS) {
  xSemaphoreTake(cmdLock, portMAX_DELAY);
  uint32_t id = ++cmdLastId;
  // คำสั่งเก่ายังไม่ถึง Node (เช่น กดวาล์วแล้วกดปั๊มต่อ) → รวมเป็นคำสั่งเดียว ไม่ให้คำสั่งแรกหาย
  if (cmdActive) {
    if (valveS < 0) valveS = cmdValveS;
    if (pumpS < 0) pumpS = cmdPumpS;
  }
  cmdActive = true;
  cmdValveS = valveS;
  cmdPumpS = pumpS;
  cmdMs = millis();
  cmdPrefs.putULong("id", id);
  xSemaphoreGive(cmdLock);
  Serial.printf("[CMD] ออกคำสั่ง #%lu: วาล์ว %s%d  ปั๊ม %s%d (ส่งไปกับ ACK)\n", (unsigned long)id,
                valveS < 0 ? "ไม่สั่ง " : "", valveS < 0 ? 0 : valveS,
                pumpS < 0 ? "ไม่สั่ง " : "", pumpS < 0 ? 0 : pumpS);
  return id;
}

bool nodeCmdPending(uint32_t* id, int16_t* valveS, int16_t* pumpS) {
  xSemaphoreTake(cmdLock, portMAX_DELAY);
  if (cmdActive && millis() - cmdMs > CMD_EXPIRE_MS) {
    Serial.printf("[CMD] คำสั่ง #%lu หมดอายุ (Node ไม่ตอบ ack)\n", (unsigned long)cmdLastId);
    cmdActive = false;
  }
  bool a = cmdActive;
  if (id) *id = cmdLastId;
  if (valveS) *valveS = cmdValveS;
  if (pumpS) *pumpS = cmdPumpS;
  xSemaphoreGive(cmdLock);
  return a;
}

bool nodeCmdOnAck(int32_t ack) {
  if (ack < 0) return false;
  xSemaphoreTake(cmdLock, portMAX_DELAY);
  bool done = cmdActive && (uint32_t)ack == cmdLastId;
  if (done) { cmdActive = false; cmdDoneId = ack; }
  xSemaphoreGive(cmdLock);
  if (done) Serial.printf("[CMD] Node ทำคำสั่ง #%ld แล้ว\n", (long)ack);
  return done;
}

uint32_t nodeCmdLastId() { return cmdLastId; }
uint32_t nodeCmdDoneId() { return cmdDoneId; }

// ต่อช่องคำสั่งท้าย buf: ,"cmd_id":7,"valve_open_s":10,"pump_on_s":30  (ช่องที่ไม่สั่งจะไม่ใส่)
static int appendCmd(char* buf, size_t size, uint32_t id, int16_t valveS, int16_t pumpS) {
  int n = snprintf(buf, size, "\"cmd_id\":%lu", (unsigned long)id);
  if (valveS >= 0) n += snprintf(buf + n, size - n, ",\"valve_open_s\":%d", valveS);
  if (pumpS >= 0)  n += snprintf(buf + n, size - n, ",\"pump_on_s\":%d", pumpS);
  return n;
}

void sendAck(const uint8_t mac[6], const NodeReading& r, SeqResult sr) {
  if (!ensurePeer(mac)) return;
  uint32_t id = 0;
  int16_t valveS = -1, pumpS = -1;
  bool hasCmd = cmdLock && nodeCmdPending(&id, &valveS, &pumpS);   // ส่งซ้ำทุกแพ็กเก็ตจนกว่า Node จะตอบ ack
  char buf[192];
  int n;
#if REPLY_CMD_ONLY
  if (!hasCmd) return;
  n = snprintf(buf, sizeof(buf), "{");
  n += appendCmd(buf + n, sizeof(buf) - n, id, valveS, pumpS);
  n += snprintf(buf + n, sizeof(buf) - n, "}");
#else
  // ACK บอก Node ด้วยว่าตอนนี้สถานะอะไร — Node เอาไปปรับรอบ deep sleep ได้ (เช่น วิกฤต = ตื่นถี่ขึ้น)
  n = snprintf(buf, sizeof(buf), "{\"ack\":%lu,\"node_id\":\"%s\",\"dup\":%d,\"st\":%u,\"gate\":%u",
               (unsigned long)r.seq, r.nodeId, sr == SeqResult::DUPLICATE ? 1 : 0,
               (unsigned)ackState, (unsigned)ackGate);
  if (hasCmd) {
    n += snprintf(buf + n, sizeof(buf) - n, ",");
    n += appendCmd(buf + n, sizeof(buf) - n, id, valveS, pumpS);
  }
  n += snprintf(buf + n, sizeof(buf) - n, "}");
#endif
  esp_err_t e = esp_now_send(mac, (const uint8_t*)buf, n);
  Serial.printf("[NOW] ตอบ Node %s: %s%s\n", r.nodeId, buf, e == ESP_OK ? "" : "  (ส่งไม่สำเร็จ)");
}