#pragma once
// ชนิดข้อมูลและตัวแปรที่ทุกโมดูลใช้ร่วมกัน
#include <Arduino.h>
#include "config.h"
#include "state_types.h"

// แพ็กเก็ตดิบจาก ESP-NOW callback → Task 1
struct RawPacket {
  uint8_t  mac[6];
  int8_t   rssi;
  uint8_t  len;
  char     data[251];
  uint32_t rxMs;
};

// ข้อมูลที่ตรวจแล้วจาก Node → Task 2
struct NodeReading {
  char     nodeId[12];
  uint32_t seq;
  float    levelCm;
  float    flowLpm;
  int      rain;       // 0/1 หรือค่า analog ก็ได้
  float    batV;       // -1 = ไม่มี
  float    distanceCm; // ระยะ ultrasonic → ผิวน้ำ (-1 = ไม่ส่งมา)
  int      rainRaw;    // ค่าดิบเซนเซอร์ฝน (-1 = ไม่ส่งมา)
  float    totalLiters;// ปริมาณน้ำสะสม (-1 = ไม่ส่งมา)
  int8_t   waterHigh;  // Node บอกว่าน้ำสูง 1/0 (-1 = ไม่ส่งมา)
  int8_t   valve;      // สถานะวาล์วที่ Node รายงาน 1 = เปิด 0 = ปิด (-1 = ไม่ส่งมา)
  int8_t   pump;       // สถานะปั๊มที่ Node รายงาน 1 = ทำงาน 0 = หยุด (-1 = ไม่ส่งมา)
  int32_t  cmdAck;     // cmd_id ล่าสุดที่ Node ทำแล้ว (-1 = ไม่ส่งมา)
  int16_t  light;      // เซนเซอร์แสง (LDR) ค่าดิบ 0–4095 (-1 = ไม่ส่งมา หรือส่งเป็น true/false)
  int8_t   lightBright;// ถ้า Node ส่ง "light": true/false → 1 = สว่าง 0 = มืด (-1 = ไม่ใช่แบบนี้)
  int8_t   rssi;
  uint32_t rxMs;
};

// คำสั่งจาก Cloud / Serial → Task 2
struct Command {
  enum Type : uint8_t { SET_MODE, SET_GATE, SET_VALVE, SET_PUMP, PHOTO, SIM_CLOG, ESTOP, FAKE_READING } type;
  float value;
  NodeReading fake;    // ใช้กับ FAKE_READING เท่านั้น
};

// ข้อความที่จะส่งขึ้น MQTT → Task 3
struct CloudMsg {
  char topic[48];
  char payload[640];
  bool storeIfOffline;
};

// แจ้งเตือน Discord/LINE → Task 3 (jpg อยู่ใน PSRAM, Task 3 เป็นคน free)
struct AlertMsg {
  char     text[400];   // ภาษาไทย 1 ตัวอักษร = 3 ไบต์
  uint8_t* jpg;
  size_t   jpgLen;
  bool     lineToo;
};

// รูปที่จะส่งขึ้น MQTT (payload อยู่ใน PSRAM, Task 3 เป็นคน free)
struct ImageMsg {
  char*  payload;   // JSON ที่มีรูป base64 อยู่ข้างใน
  size_t len;
};

// ค่าจาก BME280 (Task 1 เขียน, Task 2 อ่าน)
struct EnvData {
  bool     ok;
  float    pressureHpa;
  float    tempC;
  float    humPct;
  uint32_t ms;
};

extern QueueHandle_t qRaw;      // RawPacket
extern QueueHandle_t qReading;  // NodeReading
extern QueueHandle_t qCmd;      // Command
extern QueueHandle_t qCloud;    // CloudMsg
extern QueueHandle_t qAlert;    // AlertMsg
extern QueueHandle_t qImage;    // ImageMsg

EnvData envGet();
void    envSet(const EnvData& e);

bool     timeValid();
uint64_t epochMs();   // 0 ถ้ายังไม่ได้ sync NTP

// ส่งข้อความเข้าคิว cloud แบบไม่บล็อก
bool cloudPost(const char* topic, const char* payload, bool storeIfOffline = true);
bool alertPost(const char* text, uint8_t* jpg = nullptr, size_t jpgLen = 0, bool lineToo = false);
bool imagePost(char* payload, size_t len);   // ส่งรูปขึ้น @msg/gw/image (ไม่เก็บตอนออฟไลน์)

// Watchdog helpers
void wdtSetup();
void wdtAddThisTask();
void wdtFeed();