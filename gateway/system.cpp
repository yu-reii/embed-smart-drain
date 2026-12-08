// ตัวแปรกลาง, คิว, เวลา, watchdog, ตัวช่วยส่งข้อความ
#include "app.h"
#include <esp_task_wdt.h>
#include <sys/time.h>

QueueHandle_t qRaw, qReading, qCmd, qCloud, qAlert, qImage;

static EnvData env = {};
static portMUX_TYPE envMux = portMUX_INITIALIZER_UNLOCKED;

EnvData envGet() {
  portENTER_CRITICAL(&envMux);
  EnvData e = env;
  portEXIT_CRITICAL(&envMux);
  return e;
}

void envSet(const EnvData& e) {
  portENTER_CRITICAL(&envMux);
  env = e;
  portEXIT_CRITICAL(&envMux);
}

bool timeValid() { return time(nullptr) > 1700000000; }

uint64_t epochMs() {
  if (!timeValid()) return 0;
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return (uint64_t)tv.tv_sec * 1000ULL + tv.tv_usec / 1000;
}

bool cloudPost(const char* topic, const char* payload, bool storeIfOffline) {
  static CloudMsg m;   // ใหญ่ — ไม่วางบน stack; ป้องกันด้วย mutex
  static SemaphoreHandle_t mtx = xSemaphoreCreateMutex();
  if (xSemaphoreTake(mtx, pdMS_TO_TICKS(100)) != pdTRUE) return false;
  strlcpy(m.topic, topic, sizeof(m.topic));
  strlcpy(m.payload, payload, sizeof(m.payload));
  m.storeIfOffline = storeIfOffline;
  bool ok = xQueueSend(qCloud, &m, pdMS_TO_TICKS(50)) == pdTRUE;
  xSemaphoreGive(mtx);
  if (!ok) Serial.println("[SYS] คิว cloud เต็ม — ทิ้งข้อความ");
  return ok;
}

bool alertPost(const char* text, uint8_t* jpg, size_t jpgLen, bool lineToo) {
  AlertMsg a = {};
  strlcpy(a.text, text, sizeof(a.text));
  a.jpg = jpg;
  a.jpgLen = jpgLen;
  a.lineToo = lineToo;
  if (xQueueSend(qAlert, &a, 0) != pdTRUE) {
    if (jpg) free(jpg);
    return false;
  }
  return true;
}

bool imagePost(char* payload, size_t len) {
  ImageMsg m = {payload, len};
  if (!qImage || xQueueSend(qImage, &m, 0) != pdTRUE) {   // คิวเต็ม (เน็ตช้า) → ทิ้งรูปนี้ ไม่ให้ค้าง
    free(payload);
    return false;
  }
  return true;
}

// ---------- Watchdog ----------
void wdtSetup() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t cfg = {};
  cfg.timeout_ms = WDT_TIMEOUT_S * 1000;
  cfg.idle_core_mask = 0;
  cfg.trigger_panic = true;   // ค้างเกินเวลา → panic → รีบูตอัตโนมัติ
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
#else
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
}

void wdtAddThisTask() { esp_task_wdt_add(nullptr); }
void wdtFeed() { esp_task_wdt_reset(); }