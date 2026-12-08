// กล้อง OV2640 + Edge Impulse inference
#include "camera_ai.h"
#include "esp_camera.h"
#include "img_converters.h"
#include <Preferences.h>

#if USE_EDGE_IMPULSE
  #include EI_INCLUDE_FILE
  #include "edge-impulse-sdk/dsp/image/image.hpp"
#endif

// ---------- ไฟแฟลช (LED สีขาวบน ESP32-CAM ต่ออยู่ที่ IO4) ----------
// โหมด: OFF = ไม่เปิด, ON = เปิดทุกครั้งที่ถ่าย, AUTO = เปิดเมื่อภาพจากกล้องมืด,
//       NODE = เปิดเมื่อเซนเซอร์แสง (LDR) ที่ Node บอกว่ามืด (ช่อง "light" ใน JSON)
// ค่าเริ่มต้นอยู่ตรงนี้ (ไม่ต้องแก้ config.h) และปรับตอนรันได้ด้วยคำสั่ง flash — ค่าที่ตั้งจำไว้ใน flash memory
#ifndef FLASH_DEFAULT_MODE
#define FLASH_DEFAULT_MODE  3     // 0 = OFF, 1 = ON, 2 = AUTO (วัดจากภาพ), 3 = NODE (วัดจาก LDR ที่ Node)
#endif
#ifndef FLASH_DEFAULT_LEVEL
#define FLASH_DEFAULT_LEVEL 40    // ความสว่างแฟลช 0–255
#endif
#ifndef FLASH_DARK_TH
#define FLASH_DARK_TH       60    // ความสว่างภาพเฉลี่ย (0–255) ต่ำกว่านี้ = มืด
#endif
#define FLASH_DARK_HYST     15    // ต้องสว่างเกิน TH + 15 ถึงนับว่ากลับมาสว่าง (กันสลับไปมา)
// โหมด NODE: ค่า "light" จาก Node เป็นค่าดิบ ADC 0–4095 (หรือ true/false)
#ifndef NODE_LIGHT_DARK_TH
#define NODE_LIGHT_DARK_TH   2000  // เกณฑ์มืด (ปรับด้วยคำสั่ง flash node <ค่า> above|below)
#endif
#ifndef NODE_LIGHT_DARK_ABOVE
#define NODE_LIGHT_DARK_ABOVE 1    // 1 = ค่ามากกว่าเกณฑ์คือมืด (โมดูล LDR ทั่วไป), 0 = ค่าน้อยกว่าเกณฑ์คือมืด
#endif
#define NODE_LIGHT_HYST      100   // กันสลับไปมาแถวเกณฑ์
#define NODE_LIGHT_MAX_AGE_MS (15UL * 60 * 1000)   // ค่าจาก Node เก่ากว่านี้ → ไม่ใช้ วัดจากภาพแทน
#ifndef PIN_FLASH
  #if defined(BOARD_AI_THINKER_ESP32CAM)
    #define PIN_FLASH 4
  #else
    #define PIN_FLASH -1
  #endif
#endif
#define FLASH_LEDC_CH 7       // กล้องใช้ LEDC channel 0 / timer 0 → แฟลชใช้ channel 7 (timer 3) ไม่ชนกัน

enum { FLASH_OFF = 0, FLASH_ON = 1, FLASH_AUTO = 2, FLASH_NODE = 3 };
static volatile uint8_t flashMode = FLASH_DEFAULT_MODE;
static volatile uint8_t flashLevel = FLASH_DEFAULT_LEVEL;
static volatile uint8_t darkTh = FLASH_DARK_TH;
static bool flashReady = false;
static bool isDark = false;
static int  lastBright = -1;
static bool lastFlashUsed = false;
static const char* kModeName[] = {"OFF", "ON", "AUTO(ภาพ)", "NODE(LDR)"};
static volatile uint16_t nodeLightTh = NODE_LIGHT_DARK_TH;
static volatile uint8_t nodeDarkAbove = NODE_LIGHT_DARK_ABOVE;
static volatile int  nodeLight = -1;        // ค่าล่าสุดจาก Node (-1 = ยังไม่มี)
static volatile int8_t nodeBright = -1;     // ถ้า Node ส่ง true/false: 1 = สว่าง 0 = มืด
static volatile uint32_t nodeLightMs = 0;
static bool nodeDark = false;

static void flashWrite(uint8_t duty) {
  if (PIN_FLASH < 0) return;
  if (!flashReady) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcAttachChannel(PIN_FLASH, 5000, 8, FLASH_LEDC_CH);
#else
    ledcSetup(FLASH_LEDC_CH, 5000, 8);
    ledcAttachPin(PIN_FLASH, FLASH_LEDC_CH);
#endif
    flashReady = true;
  }
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PIN_FLASH, duty);
#else
  ledcWrite(FLASH_LEDC_CH, duty);
#endif
}

static void flashSave() {
  Preferences p;
  p.begin("cam", false);
  p.putUChar("fmode", flashMode);
  p.putUChar("flash", flashLevel);
  p.putUChar("dark", darkTh);
  p.putUShort("nlth", nodeLightTh);
  p.putUChar("nlabove", nodeDarkAbove);
  p.end();
}

static void flashLoad() {
  Preferences p;
  p.begin("cam", true);
  flashMode = p.getUChar("fmode", FLASH_DEFAULT_MODE);
  flashLevel = p.getUChar("flash", FLASH_DEFAULT_LEVEL);
  darkTh = p.getUChar("dark", FLASH_DARK_TH);
  nodeLightTh = p.getUShort("nlth", NODE_LIGHT_DARK_TH);
  nodeDarkAbove = p.getUChar("nlabove", NODE_LIGHT_DARK_ABOVE);
  p.end();
  if (flashMode > FLASH_NODE) flashMode = FLASH_DEFAULT_MODE;
}

static void flashPrint() {
  Serial.printf("[CAM] แฟลช %s  ความสว่างแฟลช %u/255\n", kModeName[flashMode], (unsigned)flashLevel);
  Serial.printf("      AUTO: ภาพมืดเมื่อ < %u (ภาพล่าสุด %d)\n", (unsigned)darkTh, lastBright);
  Serial.printf("      NODE: มืดเมื่อ light %s %u (ค่าล่าสุดจาก Node = %d%s)\n",
                nodeDarkAbove ? ">" : "<", (unsigned)nodeLightTh, nodeBright >= 0 ? nodeBright : nodeLight,
                nodeBright >= 0 ? " แบบ true/false" : "");
}

// Task 1 เรียกทุกครั้งที่ได้ข้อมูลจาก Node
void cameraNoteNodeLight(int raw, int8_t bright) {
  if (raw < 0 && bright < 0) return;
  nodeLight = raw;
  nodeBright = bright;
  nodeLightMs = millis();
  bool was = nodeDark;
  if (bright >= 0) {
    nodeDark = bright == 0;
  } else if (nodeDarkAbove) {
    if (!nodeDark && raw > nodeLightTh) nodeDark = true;
    else if (nodeDark && raw < (int)nodeLightTh - NODE_LIGHT_HYST) nodeDark = false;
  } else {
    if (!nodeDark && raw < nodeLightTh) nodeDark = true;
    else if (nodeDark && raw > (int)nodeLightTh + NODE_LIGHT_HYST) nodeDark = false;
  }
  if (flashMode == FLASH_NODE && was != nodeDark)
    Serial.printf("[CAM] Node บอกว่า%s (light=%d) → แฟลช%s\n", nodeDark ? "มืด" : "สว่าง",
                  bright >= 0 ? bright : raw, nodeDark ? "เปิดตอนถ่าย" : "ไม่เปิด");
}

// ความสว่างเฉลี่ยของภาพ 0–255: ถอด JPEG แบบย่อ 8 เท่า (320×240 → 40×30) เร็วและใช้แรมน้อย
static int jpegBrightness(const camera_fb_t* fb) {
  static uint8_t small[(320 / 8) * (240 / 8) * 2];
  if (!fb || fb->format != PIXFORMAT_JPEG || fb->width > 320 || fb->height > 240) return -1;
  if (!jpg2rgb565(fb->buf, fb->len, small, JPG_SCALE_8X)) return -1;
  int n = (fb->width / 8) * (fb->height / 8);
  uint32_t sum = 0;
  for (int i = 0; i < n; i++) {
    uint8_t hi = small[i * 2], lo = small[i * 2 + 1];
    uint8_t r = hi & 0xF8;
    uint8_t g = ((hi & 0x07) << 5) | ((lo & 0xE0) >> 3);
    uint8_t b = (lo & 0x1F) << 3;
    sum += (r * 77 + g * 150 + b * 29) >> 8;   // ความสว่างแบบที่ตาคนเห็น
  }
  return n ? sum / n : -1;
}

static camera_fb_t* grabWithFlash() {
  flashWrite(flashLevel);
  delay(150);                                   // ให้กล้องปรับแสงก่อน
  camera_fb_t* old = esp_camera_fb_get();       // ทิ้งเฟรมที่ถ่ายก่อนเปิดไฟ
  if (old) esp_camera_fb_return(old);
  camera_fb_t* fb = esp_camera_fb_get();
  flashWrite(0);
  return fb;
}

// ถ่าย 1 เฟรมตามโหมดแฟลช
static camera_fb_t* grabFrame() {
  lastFlashUsed = false;
  if (flashMode == FLASH_OFF || !flashLevel || PIN_FLASH < 0) return esp_camera_fb_get();
  if (flashMode == FLASH_ON) { lastFlashUsed = true; return grabWithFlash(); }

  // NODE: เชื่อเซนเซอร์แสงที่ Node (ถ้าค่ายังใหม่) — ไม่มีค่า/ค่าเก่า → วัดจากภาพแทนแบบ AUTO
  if (flashMode == FLASH_NODE && nodeLightMs && millis() - nodeLightMs < NODE_LIGHT_MAX_AGE_MS) {
    if (!nodeDark) return esp_camera_fb_get();
    lastFlashUsed = true;
    return grabWithFlash();
  }

  // AUTO: ถ่ายแบบไม่เปิดไฟก่อน แล้ววัดความสว่าง
  camera_fb_t* fb = esp_camera_fb_get();
  int br = jpegBrightness(fb);
  if (br >= 0) {
    lastBright = br;
    if (!isDark && br < darkTh) isDark = true;
    else if (isDark && br > darkTh + FLASH_DARK_HYST) isDark = false;
  }
  if (!isDark) return fb;            // สว่างพอ ใช้ภาพนี้เลย
  if (fb) esp_camera_fb_return(fb);  // มืด → ถ่ายใหม่แบบเปิดแฟลช
  lastFlashUsed = true;
  return grabWithFlash();
}

// คำสั่งแฟลช (จาก Serial: "flash ..." และจาก MQTT)
//   "auto" / "auto 40"  เปิดเฉพาะตอนมืด (ตั้งความสว่างแฟลชได้)
//   "on" / "on 40" / "40" เปิดทุกครั้งที่ถ่าย
//   "off" / "0"         ปิด
//   "dark 50"           ตั้งเกณฑ์มืดของโหมด AUTO (ดูค่าความสว่างจริงได้จากบรรทัด [AI])
//   "node" / "node 2000 above|below"  ใช้ LDR ที่ Node (ค่า > หรือ < เกณฑ์ = มืด)
//   ""                  แสดงค่าปัจจุบัน
void flashCommand(const char* args) {
  while (*args == ' ') args++;
  char word[8] = {}, dir[8] = {};
  int num = -1;
  if (isdigit((unsigned char)*args)) {
    num = atoi(args);
    flashMode = num > 0 ? FLASH_ON : FLASH_OFF;
    if (num > 0) flashLevel = constrain(num, 1, 255);
  } else if (sscanf(args, "%7s %d %7s", word, &num, dir) >= 1) {
    if (!strcmp(word, "auto"))     { flashMode = FLASH_AUTO; if (num > 0) flashLevel = constrain(num, 1, 255); }
    else if (!strcmp(word, "on"))  { flashMode = FLASH_ON;   if (num > 0) flashLevel = constrain(num, 1, 255); }
    else if (!strcmp(word, "off")) { flashMode = FLASH_OFF; }
    else if (!strcmp(word, "dark") && num >= 0) { darkTh = constrain(num, 0, 255); }
    else if (!strcmp(word, "node")) {
      flashMode = FLASH_NODE;
      if (num >= 0) nodeLightTh = constrain(num, 0, 4095);
      if (!strcmp(dir, "above")) nodeDarkAbove = 1;
      else if (!strcmp(dir, "below")) nodeDarkAbove = 0;
      nodeDark = false;
      if (nodeLightMs) cameraNoteNodeLight(nodeLight, nodeBright);   // คำนวณใหม่ตามเกณฑ์ใหม่
    }
    else { Serial.println("[CAM] ใช้: flash node [เกณฑ์] [above|below] | flash auto [0-255] | flash on [0-255] | flash off | flash dark <0-255>"); }
  } else {
    flashPrint();
    return;
  }
  flashSave();
  flashPrint();
  if (flashMode != FLASH_OFF && flashLevel) { flashWrite(flashLevel); delay(1000); flashWrite(0); }   // เปิดให้ดู 1 วินาที
}

int  cameraLastBrightness() { return lastBright; }
bool cameraLastFlashUsed() { return lastFlashUsed; }

static const int CAP_W = 320;   // QVGA
static const int CAP_H = 240;
static bool camReady = false;
static float simClog = 0.0f;

void aiSetSimulatedClog(float p) { simClog = constrain(p, 0.0f, 1.0f); }

bool cameraInit() {
  if (!psramFound()) {
    Serial.println("[CAM] ไม่พบ PSRAM — ESP32-S3: ตั้ง Tools > PSRAM = OPI PSRAM / ESP32-CAM: เลือก Board = AI Thinker ESP32-CAM");
    return false;
  }
  camera_config_t c = {};
  c.pin_pwdn     = CAM_PIN_PWDN;
  c.pin_reset    = CAM_PIN_RESET;
  c.pin_xclk     = CAM_PIN_XCLK;
  c.pin_sccb_sda = CAM_PIN_SIOD;
  c.pin_sccb_scl = CAM_PIN_SIOC;
  c.pin_d7 = CAM_PIN_D7; c.pin_d6 = CAM_PIN_D6; c.pin_d5 = CAM_PIN_D5; c.pin_d4 = CAM_PIN_D4;
  c.pin_d3 = CAM_PIN_D3; c.pin_d2 = CAM_PIN_D2; c.pin_d1 = CAM_PIN_D1; c.pin_d0 = CAM_PIN_D0;
  c.pin_vsync = CAM_PIN_VSYNC;
  c.pin_href  = CAM_PIN_HREF;
  c.pin_pclk  = CAM_PIN_PCLK;
  c.xclk_freq_hz = 20000000;
  c.ledc_timer   = LEDC_TIMER_0;     // servo ใช้ timer 1,2 (ดู actuators.cpp)
  c.ledc_channel = LEDC_CHANNEL_0;
  c.pixel_format = PIXFORMAT_JPEG;   // JPEG ใช้ได้ทั้งส่ง Discord และแปลงเป็น RGB ให้ AI
  c.frame_size   = FRAMESIZE_QVGA;
  c.jpeg_quality = 12;
  c.fb_count     = 1;
  c.fb_location  = CAMERA_FB_IN_PSRAM;
  c.grab_mode    = CAMERA_GRAB_LATEST;

  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) {
    Serial.printf("[CAM] init ล้มเหลว 0x%x\n", err);
    return false;
  }
  sensor_t* s = esp_camera_sensor_get();
  if (s) {
    s->set_vflip(s, 0);
    s->set_hmirror(s, 0);
    if (s->id.PID == OV3660_PID) { s->set_vflip(s, 1); s->set_brightness(s, 1); s->set_saturation(s, -2); }
    Serial.printf("[CAM] sensor PID 0x%x\n", s->id.PID);   // ปรับ vflip/hmirror ถ้าภาพกลับหัว
  }

  // ทิ้งเฟรมแรก ๆ ให้กล้องปรับแสงก่อน
  for (int i = 0; i < 3; i++) {
    camera_fb_t* fb = esp_camera_fb_get();
    if (fb) esp_camera_fb_return(fb);
  }
  camReady = true;
  flashLoad();
  if (PIN_FLASH >= 0) flashWrite(0);   // ให้แฟลชดับตั้งแต่บูต
  Serial.println("[CAM] พร้อม");
  flashPrint();
  return true;
}

static uint8_t* copyToPsram(const uint8_t* src, size_t len) {
  uint8_t* p = (uint8_t*)ps_malloc(len);
  if (p) memcpy(p, src, len);
  return p;
}

uint8_t* cameraCaptureJpeg(size_t* len) {
  *len = 0;
  if (!camReady) return nullptr;
  camera_fb_t* fb = grabFrame();
  if (!fb) return nullptr;
  uint8_t* out = copyToPsram(fb->buf, fb->len);
  if (out) *len = fb->len;
  esp_camera_fb_return(fb);   // คืนบัฟเฟอร์ทุกครั้ง ไม่งั้นกล้องค้าง
  return out;
}

#if USE_EDGE_IMPULSE
static uint8_t* snapshot = nullptr;   // RGB888 ใน PSRAM

static int eiGetData(size_t offset, size_t length, float* out) {
  size_t px = offset * 3;
  for (size_t i = 0; i < length; i++, px += 3) {
    // fmt2rgb888 ให้ลำดับ BGR → แพ็กเป็น 0xRRGGBB ตามที่ Edge Impulse ต้องการ
    out[i] = (snapshot[px + 2] << 16) + (snapshot[px + 1] << 8) + snapshot[px];
  }
  return 0;
}
#endif

AiResult aiCaptureAndClassify(uint8_t** jpgOut, size_t* jpgLen) {
  AiResult r = {};
  strlcpy(r.topLabel, "-", sizeof(r.topLabel));
  if (jpgOut) { *jpgOut = nullptr; *jpgLen = 0; }
  if (!camReady) return r;

  uint32_t t0 = millis();
  camera_fb_t* fb = grabFrame();
  if (!fb) { Serial.println("[AI] ถ่ายภาพไม่ได้"); return r; }

  if (jpgOut) {
    *jpgOut = copyToPsram(fb->buf, fb->len);
    if (*jpgOut) *jpgLen = fb->len;
  }

#if USE_EDGE_IMPULSE
  if (!snapshot) snapshot = (uint8_t*)ps_malloc(CAP_W * CAP_H * 3);
  bool converted = snapshot && fmt2rgb888(fb->buf, fb->len, PIXFORMAT_JPEG, snapshot);
  esp_camera_fb_return(fb);
  if (!converted) { Serial.println("[AI] แปลงภาพไม่สำเร็จ"); return r; }

  ei::image::processing::crop_and_interpolate_rgb888(
      snapshot, CAP_W, CAP_H, snapshot, EI_CLASSIFIER_INPUT_WIDTH, EI_CLASSIFIER_INPUT_HEIGHT);

  signal_t signal;
  signal.total_length = EI_CLASSIFIER_INPUT_WIDTH * EI_CLASSIFIER_INPUT_HEIGHT;
  signal.get_data = &eiGetData;

  ei_impulse_result_t res = {};
  EI_IMPULSE_ERROR err = run_classifier(&signal, &res, false);
  if (err != EI_IMPULSE_OK) { Serial.printf("[AI] run_classifier error %d\n", err); return r; }

  #if EI_CLASSIFIER_OBJECT_DETECTION == 1
    // FOMO: รวมพื้นที่ช่องที่เจอขยะ ÷ พื้นที่ภาพ = % อุดตัน
    float area = 0;
    for (uint32_t i = 0; i < res.bounding_boxes_count; i++) {
      const auto& bb = res.bounding_boxes[i];
      if (bb.value <= 0) continue;
      area += (float)bb.width * bb.height;
    }
    r.clogProb = min(1.0f, area / (float)(EI_CLASSIFIER_INPUT_WIDTH * EI_CLASSIFIER_INPUT_HEIGHT));
    snprintf(r.topLabel, sizeof(r.topLabel), "boxes:%u", (unsigned)res.bounding_boxes_count);
    r.topProb = r.clogProb;
  #else
    for (size_t i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++) {
      const auto& c = res.classification[i];
      if (c.value > r.topProb) { r.topProb = c.value; strlcpy(r.topLabel, c.label, sizeof(r.topLabel)); }
      if (strcmp(c.label, AI_CLOG_LABEL) == 0) r.clogProb = c.value;
    }
  #endif
#else
  esp_camera_fb_return(fb);
  r.clogProb = simClog;   // โหมดจำลอง
  r.topProb  = simClog;
  strlcpy(r.topLabel, simClog >= AI_CLOG_THRESHOLD ? "clogged(sim)" : "clear(sim)", sizeof(r.topLabel));
#endif

  r.ok = true;
  r.inferMs = millis() - t0;
  Serial.printf("[AI] %s %.2f  clog=%.2f  %ums  แสง=%d%s\n", r.topLabel, r.topProb, r.clogProb, (unsigned)r.inferMs,
                lastBright, lastFlashUsed ? " (เปิดแฟลช)" : "");
  return r;
}