#include "cloud.h"
#include <esp_heap_caps.h>
#include "camera_ai.h"
#include "snf.h"
#include "espnow_link.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// ---------------- Topics ----------------
//  @msg/raw/<node_id>   ข้อมูลดิบจากแต่ละ Node (แยก topic ตาม node_id)
//  @shadow/data/update  สถานะล่าสุด → Feed/Dashboard ของ NETPIE
//  @msg/gw/event        เหตุการณ์ (เปลี่ยนสถานะ, บูต, แจ้งเตือน)
//  @msg/gw/pdr          สถิติ Packet Delivery Rate
//  @msg/gw/status       สถานะล่าสุด (เหมือน Shadow) สำหรับหน้าเว็บ
//  @msg/gw/cmd          (subscribe) คำสั่งจาก Dashboard
static const char* TOPIC_CMD = "@msg/gw/cmd";

static WiFiClient netClient;
static PubSubClient mqtt(netClient);
static bool wifiWasUp = false;
static uint32_t wifiDownSince = 0, lastWifiTry = 0, lastMqttTry = 0, lastPdrMs = 0;

// แจ้งเตือนที่ยังส่งไม่ได้ (เก็บไว้ 1 รายการ)
static AlertMsg pending = {};
static bool hasPending = false;
static uint8_t pendingTries = 0;
static uint32_t lastPendingTry = 0;

bool mqttIsConnected() { return mqtt.connected(); }

// ---------------- MQTT ----------------
static void onMqttMessage(char* topic, byte* payload, unsigned int len) {
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) return;
  Serial.printf("[MQTT] คำสั่ง %.*s\n", (int)len, (const char*)payload);
  Command c = {};
  auto send = [&](Command::Type t, float v) { c.type = t; c.value = v; xQueueSend(qCmd, &c, 0); };
  if (doc["mode"].is<const char*>()) send(Command::SET_MODE, strcmp(doc["mode"], "manual") == 0 ? 1 : 0);
  if (doc["gate"].is<int>())     send(Command::SET_GATE, doc["gate"].as<int>());
  // สั่งวาล์ว (จากหน้าเว็บ/Dashboard): {"valve":1} หรือ {"valve":true} = เปิด VALVE_OPEN_S วินาที, {"valve":0} = ปิด
  //                                    {"valve_open_s":20} = เปิด 20 วินาที (รูปแบบเดียวกับที่ส่งให้ Node)
  JsonVariantConst v = doc["valve"];
  if (v.is<bool>())            send(Command::SET_VALVE, v.as<bool>() ? VALVE_OPEN_S : 0);
  else if (v.is<int>())        send(Command::SET_VALVE, v.as<int>() ? VALVE_OPEN_S : 0);
  if (doc["valve_open_s"].is<int>()) send(Command::SET_VALVE, constrain(doc["valve_open_s"].as<int>(), 0, 3600));
  // สั่งปั๊ม: {"pump":1} / {"pump":true} = เปิด PUMP_ON_S วินาที, {"pump":0} = หยุด, {"pump_on_s":30} = เปิด 30 วินาที
  JsonVariantConst pm = doc["pump"];
  if (pm.is<bool>())           send(Command::SET_PUMP, pm.as<bool>() ? PUMP_ON_S : 0);
  else if (pm.is<int>())       send(Command::SET_PUMP, pm.as<int>() ? PUMP_ON_S : 0);
  if (doc["pump_on_s"].is<int>()) send(Command::SET_PUMP, constrain(doc["pump_on_s"].as<int>(), 0, 3600));
  if (doc["photo"].is<int>())    send(Command::PHOTO, 1);
  if (doc["sim_clog"].is<float>()) send(Command::SIM_CLOG, doc["sim_clog"].as<float>());
  // แฟลช: {"flash":"auto"} {"flash":"on"} {"flash":"off"} {"flash":40} {"flash_dark":50}
  if (doc["flash"].is<const char*>()) flashCommand(doc["flash"].as<const char*>());
  else if (doc["flash"].is<int>()) { char b[8]; snprintf(b, sizeof(b), "%d", doc["flash"].as<int>()); flashCommand(b); }
  if (doc["flash_dark"].is<int>()) { char b[16]; snprintf(b, sizeof(b), "dark %d", doc["flash_dark"].as<int>()); flashCommand(b); }
  if (doc["estop"].is<int>())    send(Command::ESTOP, 1);
}

static bool publishNow(const char* topic, const char* payload) {
  if (!mqtt.connected()) return false;
  bool ok = mqtt.publish(topic, payload);
  mqtt.loop();
  return ok;
}

static bool publishPaced(const char* topic, const char* payload) {
  bool ok = publishNow(topic, payload);
  vTaskDelay(pdMS_TO_TICKS(30));   // ทยอยส่ง ไม่ยิงรัวใส่ broker
  return ok;
}

static void publishOrStore(const CloudMsg& m) {
  // มีของค้างอยู่ → ต่อท้ายไฟล์ก่อน เพื่อให้ลำดับเวลาไม่สลับ (NETPIE ไม่รับ timestamp ที่เก่ากว่าค่าล่าสุด)
  if (mqtt.connected() && !snfHasBacklog()) {
    if (publishNow(m.topic, m.payload)) return;
  }
  if (m.storeIfOffline) snfAppend(m.topic, m.payload);
}

static void mqttTick(uint32_t now) {
  if (WiFi.status() != WL_CONNECTED) return;
  if (mqtt.connected()) { mqtt.loop(); return; }
  if (now - lastMqttTry < 5000) return;
  lastMqttTry = now;
  Serial.print("[MQTT] เชื่อม NETPIE... ");
  if (mqtt.connect(NETPIE_CLIENT_ID, NETPIE_TOKEN, NETPIE_SECRET)) {
    Serial.println("OK");
    mqtt.subscribe(TOPIC_CMD);
  } else {
    Serial.printf("ไม่สำเร็จ rc=%d\n", mqtt.state());
  }
}

// ---------------- WiFi ----------------
static void wifiTick(uint32_t now) {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasUp) {
      wifiWasUp = true;
      wifiDownSince = 0;
      int ch = WiFi.channel();
      Serial.printf("[WiFi] เชื่อมแล้ว IP=%s channel=%d\n", WiFi.localIP().toString().c_str(), ch);
      if (ch != ESPNOW_CHANNEL)
        Serial.printf("[WiFi] ⚠️ WiFi อยู่ channel %d แต่ตั้ง ESPNOW_CHANNEL = %d → Node จะส่งไม่ถึง!\n"
                      "       แก้ ESPNOW_CHANNEL ใน config.h ของ Gateway และ Node เป็น %d\n", ch, ESPNOW_CHANNEL, ch);
      configTzTime(TZ_INFO, "pool.ntp.org", "time.navy.mi.th");
    }
    return;
  }
  if (wifiWasUp) { wifiWasUp = false; Serial.println("[WiFi] หลุด"); }
  if (!wifiDownSince) wifiDownSince = now;
  if (now - lastWifiTry > 15000) {
    static uint8_t tries = 0;
    lastWifiTry = now;
    WiFi.disconnect();
    tries++;
    if (tries % 3 == 0) {
      // ลองช่องเดิม 2 รอบแล้วไม่ติด → สแกนทุกช่อง (hotspot มือถือมักเปลี่ยนช่องทุกครั้งที่เปิดใหม่)
      Serial.printf("[WiFi] หา \"%s\" ที่ channel %d ไม่เจอ → ลองสแกนทุกช่อง\n", WIFI_SSID, ESPNOW_CHANNEL);
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    } else {
      Serial.printf("[WiFi] กำลังเชื่อม \"%s\" (channel %d)...\n", WIFI_SSID, ESPNOW_CHANNEL);
      WiFi.begin(WIFI_SSID, WIFI_PASS, ESPNOW_CHANNEL);   // ระบุ channel → ไม่สแกนทุกช่อง ESP-NOW ไม่หลุด
    }
  }
  if (now - wifiDownSince > WIFI_RESTART_MS) {
    Serial.println("[WiFi] หลุดนานเกิน → รีสตาร์ท (สถานะประตูจะกู้คืนจาก NVS)");
    delay(100);
    ESP.restart();
  }
}

// ---------------- Discord / LINE ----------------
static bool discordSend(const char* text, const uint8_t* jpg, size_t jpgLen) {
  const char* url = DISCORD_WEBHOOK_URL;
  if (!url[0]) { Serial.println("[ALERT] ยังไม่ได้ใส่ DISCORD_WEBHOOK_URL ใน config.h → ไม่ส่ง"); return true; }
  const char* hostStart = strstr(url, "://");
  if (!hostStart) { Serial.println("[ALERT] DISCORD_WEBHOOK_URL ผิดรูปแบบ (ต้องขึ้นต้นด้วย https://)"); return false; }
  hostStart += 3;
  const char* pathStart = strchr(hostStart, '/');
  if (!pathStart) { Serial.println("[ALERT] DISCORD_WEBHOOK_URL ผิดรูปแบบ"); return false; }
  Serial.printf("[ALERT] กำลังส่ง Discord (รูป %u bytes) RAM ว่าง=%u ก้อนใหญ่สุด=%u\n", (unsigned)jpgLen,
                (unsigned)ESP.getFreeHeap(),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  String host(hostStart, pathStart - hostStart);
  IPAddress ip;
  if (!WiFi.hostByName(host.c_str(), ip)) {
    Serial.printf("[ALERT] หา IP ของ %s ไม่ได้ (DNS ล้มเหลว — เน็ตจาก hotspot มีปัญหา)\n", host.c_str());
    return false;
  }

  WiFiClientSecure cli;
  cli.setInsecure();   // โปรโตไทป์: ไม่ตรวจใบรับรอง
  cli.setTimeout(10000);
  if (!cli.connect(host.c_str(), 443)) {
    char err[96] = "";
    int code = cli.lastError(err, sizeof(err));
    Serial.printf("[ALERT] ต่อ Discord ไม่ได้ (IP %s) error %d: %s  ก้อน RAM ใหญ่สุด=%u — จะลองใหม่ทุก 30 วิ\n",
                  ip.toString().c_str(), code, err,
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return false;
  }

  JsonDocument j;
  j["content"] = text;
  String json;
  serializeJson(j, json);

  const String b = "gwboundary" + String(millis());
  String head = "--" + b + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\n"
                "Content-Type: application/json\r\n\r\n" + json + "\r\n";
  if (jpg && jpgLen) {
    head += "--" + b + "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"grate.jpg\"\r\n"
            "Content-Type: image/jpeg\r\n\r\n";
  }
  String tail = String((jpg && jpgLen) ? "\r\n" : "") + "--" + b + "--\r\n";
  size_t total = head.length() + ((jpg && jpgLen) ? jpgLen : 0) + tail.length();

  cli.printf("POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: esp32-gateway\r\n"
             "Content-Type: multipart/form-data; boundary=%s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
             pathStart, host.c_str(), b.c_str(), (unsigned)total);
  cli.print(head);
  if (jpg && jpgLen) {
    for (size_t i = 0; i < jpgLen; i += 1024) {
      cli.write(jpg + i, min((size_t)1024, jpgLen - i));
      wdtFeed();
    }
  }
  cli.print(tail);

  String status = cli.readStringUntil('\n');
  cli.stop();
  bool ok = status.indexOf(" 200") > 0 || status.indexOf(" 204") > 0;
  status.trim();
  Serial.printf("[ALERT] Discord ตอบ: %s %s\n", status.length() ? status.c_str() : "(ไม่ตอบ)",
                ok ? "✅ ส่งสำเร็จ" : "❌ ไม่สำเร็จ (400/401/404 = ลิงก์ webhook ผิดหรือถูกลบ)");
  return ok;
}

static bool lineSend(const char* text) {
  if (!LINE_CHANNEL_TOKEN[0] || !LINE_TO_ID[0]) return true;
  WiFiClientSecure cli;
  cli.setInsecure();
  HTTPClient http;
  http.setTimeout(10000);
  if (!http.begin(cli, "https://api.line.me/v2/bot/message/push")) return false;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", String("Bearer ") + LINE_CHANNEL_TOKEN);
  JsonDocument j;
  j["to"] = LINE_TO_ID;
  JsonObject m = j["messages"].add<JsonObject>();
  m["type"] = "text";
  m["text"] = text;
  String body;
  serializeJson(j, body);
  int code = http.POST(body);
  http.end();
  Serial.printf("[ALERT] LINE: %d\n", code);
  return code == 200;
}

static bool sendAlert(const AlertMsg& a) {
  bool ok = discordSend(a.text, a.jpg, a.jpgLen);
  wdtFeed();
  if (a.lineToo) ok = lineSend(a.text) && ok;
  return ok;
}

static void dropPending() {
  if (hasPending && pending.jpg) free(pending.jpg);
  pending = {};
  hasPending = false;
}

static void alertTick(uint32_t now) {
  AlertMsg a;
  while (xQueueReceive(qAlert, &a, 0) == pdTRUE) {
    if (WiFi.status() == WL_CONNECTED && sendAlert(a)) {
      if (a.jpg) free(a.jpg);
      continue;
    }
    dropPending();          // เก็บเฉพาะอันล่าสุดไว้ส่งทีหลัง
    pending = a;
    hasPending = true;
    pendingTries = 0;
    lastPendingTry = now;
  }
  if (hasPending && WiFi.status() == WL_CONNECTED && now - lastPendingTry > 30000) {
    lastPendingTry = now;
    if (sendAlert(pending) || ++pendingTries >= 5) dropPending();
  }
}

// ---------------- รูปขึ้น Dashboard ----------------
// รูปใหญ่กว่าบัฟเฟอร์ MQTT → ส่งแบบทยอยเขียน (beginPublish/write/endPublish) ไม่ต้องจองบัฟเฟอร์ใหญ่
static void imageTick() {
  ImageMsg m;
  if (xQueueReceive(qImage, &m, 0) != pdTRUE) return;
  if (mqtt.connected()) {
    bool ok = mqtt.beginPublish("@msg/gw/image", m.len, false);
    for (size_t i = 0; ok && i < m.len; i += 1024) {
      size_t n = min((size_t)1024, m.len - i);
      ok = mqtt.write((const uint8_t*)m.payload + i, n) == n;
      wdtFeed();
    }
    ok = ok && mqtt.endPublish();
    Serial.printf("[IMG] ส่งรูปขึ้น @msg/gw/image %u bytes %s\n", (unsigned)m.len, ok ? "✅" : "❌");
  } else {
    Serial.println("[IMG] MQTT ยังไม่เชื่อม → ข้ามรูปนี้ (รูปไม่เก็บไว้ส่งทีหลัง)");
  }
  free(m.payload);
}

// ---------------- PDR ----------------
static void publishPdr() {
  JsonDocument d;
  JsonArray arr = d["nodes"].to<JsonArray>();
  uint32_t now = millis();
  for (size_t i = 0; i < nodeCount(); i++) {
    NodeStats* s = nodeAt(i);
    JsonObject o = arr.add<JsonObject>();
    o["id"] = s->id;
    o["rx"] = s->received;
    o["lost"] = s->lost;
    o["dup"] = s->duplicates;
    o["resets"] = s->resets;
    o["invalid"] = s->invalid;
    o["pdr"] = serialized(String(s->pdr() * 100.0f, 2));
    o["rssi"] = s->lastRssi;
    o["age_s"] = s->seen ? (now - s->lastRxMs) / 1000 : -1;
  }
  d["q_drops"] = rawQueueDrops();
  d["snf_bytes"] = snfBacklogBytes();
  d["snf_dropped"] = snfDropped();
  if (timeValid()) d["ts"] = epochMs();
  char buf[512];
  serializeJson(d, buf, sizeof(buf));
  CloudMsg m = {};
  strlcpy(m.topic, "@msg/gw/pdr", sizeof(m.topic));
  strlcpy(m.payload, buf, sizeof(m.payload));
  m.storeIfOffline = false;   // สถิติสะสมอยู่แล้ว ไม่ต้องเก็บย้อนหลัง
  publishOrStore(m);
}

// ---------------- Task ----------------
void cloudTask(void*) {
  wdtAddThisTask();
  snfBegin();
  mqtt.setServer(NETPIE_HOST, NETPIE_PORT);
  mqtt.setBufferSize(1024);
  mqtt.setKeepAlive(30);
  mqtt.setSocketTimeout(5);
  mqtt.setCallback(onMqttMessage);
  WiFi.begin(WIFI_SSID, WIFI_PASS, ESPNOW_CHANNEL);
  lastWifiTry = millis();

  static CloudMsg m;
  for (;;) {
    wdtFeed();
    uint32_t now = millis();
    wifiTick(now);
    mqttTick(now);

    for (int i = 0; i < 10 && xQueueReceive(qCloud, &m, 0) == pdTRUE; i++) publishOrStore(m);

    if (mqtt.connected() && snfHasBacklog()) {
      int n = snfFlush(publishPaced, SNF_FLUSH_BATCH);
      if (n) Serial.printf("[SNF] ส่งข้อมูลค้าง %d รายการ เหลือ %u bytes\n", n, (unsigned)snfBacklogBytes());
    }

    alertTick(now);
    imageTick();

    if (now - lastPdrMs >= PDR_PERIOD_MS) { lastPdrMs = now; publishPdr(); }

    vTaskDelay(pdMS_TO_TICKS(20));
  }
}