#pragma once
#include "app.h"

struct AiResult {
  bool     ok;
  float    clogProb;     // 0..1  (classification = prob ของคลาส clogged, FOMO = สัดส่วนพื้นที่ที่เจอขยะ)
  char     topLabel[16];
  float    topProb;
  uint32_t inferMs;
};

bool     cameraInit();
// ถ่าย 1 ภาพ แล้วรันโมเดล. ถ้า jpgOut != nullptr จะคืนสำเนา JPEG ใน PSRAM (ผู้รับต้อง free)
AiResult aiCaptureAndClassify(uint8_t** jpgOut = nullptr, size_t* jpgLen = nullptr);
// ถ่ายภาพอย่างเดียว คืนสำเนา JPEG ใน PSRAM (ผู้รับต้อง free)
uint8_t* cameraCaptureJpeg(size_t* len);
void     aiSetSimulatedClog(float p);   // ใช้ตอน USE_EDGE_IMPULSE = 0

// แฟลช: "node [เกณฑ์] [above|below]" / "auto [ระดับ]" / "on [ระดับ]" / "off" / "dark <เกณฑ์>" / "" = แสดงค่า
void     flashCommand(const char* args);
int      cameraLastBrightness();   // ความสว่างภาพล่าสุด 0–255 (-1 = ยังไม่วัด, วัดเฉพาะโหมด AUTO)
bool     cameraLastFlashUsed();    // ภาพล่าสุดเปิดแฟลชไหม
void     cameraNoteNodeLight(int raw, int8_t bright);   // ค่า "light" จาก Node: raw 0–4095 หรือ bright 1/0 (-1 = ไม่มี)