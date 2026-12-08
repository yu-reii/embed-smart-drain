/*
 * Smart Flood Gate — Gateway (ESP32-S3 + OV2640)
 *
 *  Task 1 sensorTask  (core 0) : รับ ESP-NOW → ตรวจ JSON/seq/node_id → ACK → BME280
 *  Task 2 controlTask (core 1) : AI (Edge Impulse) → state machine → Servo/ปั๊ม/หน้าปัด
 *  Task 3 cloudTask   (core 0) : WiFi → MQTT NETPIE → Store-and-Forward → Discord/LINE
 *
 *  Arduino IDE: ESP32-CAM → Board = AI Thinker ESP32-CAM, Partition = Huge APP (3MB No OTA/1MB SPIFFS)
 *               ESP32-S3  → Board = ESP32S3 Dev Module, PSRAM = OPI PSRAM, Partition = Huge APP
 *               เลือกบอร์ดใน config.h ให้ตรงด้วย
 *  ค่าที่ต้องแก้ทั้งหมดอยู่ใน config.h
 */
#include "app.h"
#include "camera_ai.h"
#include "espnow_link.h"
#include "actuators.h"
#include "cloud.h"
#include "tasks.h"
#include <WiFi.h>
#include "freertos/idf_additions.h"

static const char* resetReasonStr(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "power_on";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:  return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT:      return "other_wdt";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP:return "deepsleep";
    default:               return "other";
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);
  const char* rr = resetReasonStr(esp_reset_reason());
  Serial.printf("\n=== Gateway boot (reset: %s) ===\n", rr);

  // คิวใหญ่ไปอยู่ใน PSRAM → เหลือ RAM ภายในให้ HTTPS (Discord) ซึ่งต้องใช้ RAM ภายในก้อนใหญ่
  qRaw     = xQueueCreateWithCaps(10, sizeof(RawPacket), MALLOC_CAP_SPIRAM);
  qReading = xQueueCreate(10, sizeof(NodeReading));
  qCmd     = xQueueCreate(10, sizeof(Command));
  qCloud   = xQueueCreateWithCaps(20, sizeof(CloudMsg), MALLOC_CAP_SPIRAM);
  qAlert   = xQueueCreateWithCaps(4,  sizeof(AlertMsg), MALLOC_CAP_SPIRAM);
  qImage   = xQueueCreate(2, sizeof(ImageMsg));   // เก็บแค่ pointer รูปจริงอยู่ใน PSRAM
  if (!qRaw || !qCloud || !qAlert) {   // ไม่มี PSRAM → ใช้ RAM ปกติ
    if (!qRaw)   qRaw   = xQueueCreate(10, sizeof(RawPacket));
    if (!qCloud) qCloud = xQueueCreate(20, sizeof(CloudMsg));
    if (!qAlert) qAlert = xQueueCreate(4,  sizeof(AlertMsg));
  }

  actuatorsInit();
  controlRestoreAtBoot();          // สั่งประตู/ปั๊มตามสถานะก่อนไฟดับทันที

  cameraInit();

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);            // ปิด power save ไม่งั้น ESP-NOW รับตกหล่น
  WiFi.setAutoReconnect(false);    // cloudTask จัดการ reconnect เอง (ล็อก channel ไว้)
  espnowInit();

  wdtSetup();

  char boot[160];
  snprintf(boot, sizeof(boot), "{\"type\":\"boot\",\"detail\":\"reset=%s boots=%u restored=%s\"}",
           rr, (unsigned)bootCount(), stateName(persistedState()));
  cloudPost("@msg/gw/event", boot, true);
  if (esp_reset_reason() == ESP_RST_TASK_WDT || esp_reset_reason() == ESP_RST_PANIC ||
      esp_reset_reason() == ESP_RST_BROWNOUT) {
    char t[200];
    snprintf(t, sizeof(t), "♻️ Gateway กู้คืนตัวเองหลังรีบูต (%s) สถานะ %s", rr, stateName(persistedState()));
    alertPost(t);
  }

  xTaskCreatePinnedToCore(sensorTask,  "sensor",  6144,  nullptr, 4, nullptr, 0);
  xTaskCreatePinnedToCore(controlTask, "control", 16384, nullptr, 3, nullptr, 1);
  xTaskCreatePinnedToCore(cloudTask,   "cloud",   12288, nullptr, 2, nullptr, 0);

  Serial.println("คำสั่ง Serial: fake <level> [flow] [rain] | clog <0-1> | valve <0|1|วินาที> | gate <0|50|100> | pump <0|1|วินาที> | flash auto/on/off/dark | auto | estop | photo | stats");
}

// ---------- คำสั่งทดสอบผ่าน Serial Monitor (ไม่ต้องมี Node ก็ทดสอบได้) ----------
static void handleSerialLine(char* line) {
  Command c = {};
  char cmd[12] = {};
  float a = 0, b = 0, d = 0;
  int n = sscanf(line, "%11s %f %f %f", cmd, &a, &b, &d);
  if (n < 1) return;

  if (!strcmp(cmd, "fake")) {
    c.type = Command::FAKE_READING;
    strlcpy(c.fake.nodeId, CONTROL_NODE_ID, sizeof(c.fake.nodeId));
    c.fake.levelCm = a;
    c.fake.flowLpm = n >= 3 ? b : 1.0f;
    c.fake.rain = n >= 4 ? (int)d : 0;
    c.fake.batV = -1;
    c.fake.distanceCm = -1;
    c.fake.rainRaw = -1;
    c.fake.totalLiters = -1;
    c.fake.waterHigh = -1;
    c.fake.valve = -1;
    c.fake.pump = -1;
    c.fake.light = -1;
    c.fake.lightBright = -1;
    c.fake.cmdAck = -1;
  } else if (!strcmp(cmd, "clog"))  { c.type = Command::SIM_CLOG; c.value = a; }
  else if (!strcmp(cmd, "gate"))    { c.type = Command::SET_GATE; c.value = a; }
  else if (!strcmp(cmd, "pump"))    { c.type = Command::SET_PUMP; c.value = a > 1.5f ? a : a > 0.5f ? PUMP_ON_S : 0; }  // pump 1 / pump 0 / pump 30 (วินาที)
  else if (!strcmp(cmd, "valve"))   { c.type = Command::SET_VALVE; c.value = a > 1.5f ? a : a > 0.5f ? VALVE_OPEN_S : 0; }  // valve 1 / valve 0 / valve 20 (วินาที)
  else if (!strcmp(cmd, "auto"))    { c.type = Command::SET_MODE; c.value = 0; }
  else if (!strcmp(cmd, "estop"))   { c.type = Command::ESTOP; }
  else if (!strcmp(cmd, "photo"))   { c.type = Command::PHOTO; }
  else if (!strcmp(cmd, "flash"))   { flashCommand(strstr(line, "flash") + 5); return; }  // flash auto 40 | flash on 40 | flash off | flash dark 50
  else if (!strcmp(cmd, "stats")) {
    for (size_t i = 0; i < nodeCount(); i++) {
      NodeStats* s = nodeAt(i);
      Serial.printf("%s rx=%u lost=%u dup=%u resets=%u invalid=%u PDR=%.1f%% rssi=%d\n", s->id,
                    (unsigned)s->received, (unsigned)s->lost, (unsigned)s->duplicates, (unsigned)s->resets,
                    (unsigned)s->invalid, s->pdr() * 100, s->lastRssi);
    }
    Serial.printf("heap=%u psram=%u mqtt=%d\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
                  mqttIsConnected());
    return;
  } else {
    Serial.println("ไม่รู้จักคำสั่ง");
    return;
  }
  xQueueSend(qCmd, &c, 0);
}

void loop() {
  static char line[64];
  static size_t len = 0;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      if (len) { line[len] = '\0'; handleSerialLine(line); len = 0; }
    } else if (len < sizeof(line) - 1) {
      line[len++] = ch;
    }
  }
  vTaskDelay(pdMS_TO_TICKS(50));
}