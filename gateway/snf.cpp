// เก็บข้อความ MQTT ลงไฟล์ตอนออฟไลน์ แล้วทยอยส่งตามลำดับเวลาเดิมเมื่อกลับมาออนไลน์
// รูปแบบไฟล์: 1 บรรทัด = "<topic>\t<payload>\n"
// ตำแหน่งที่ส่งไปแล้วเก็บใน /snf.off → ไฟดับกลางทางก็ส่งต่อจากจุดเดิมได้
#include "snf.h"
#include <LittleFS.h>

static const char* DATA_FILE = "/snf.jsonl";
static const char* OFF_FILE  = "/snf.off";
static uint32_t dropped = 0;
static bool fsOk = false;

static uint32_t readOffset() {
  File f = LittleFS.open(OFF_FILE, "r");
  if (!f) return 0;
  uint32_t off = 0;
  f.read((uint8_t*)&off, sizeof(off));
  f.close();
  return off;
}

static void writeOffset(uint32_t off) {
  File f = LittleFS.open(OFF_FILE, "w");
  if (!f) return;
  f.write((const uint8_t*)&off, sizeof(off));
  f.close();
}

static uint32_t dataSize() {
  File f = LittleFS.open(DATA_FILE, "r");
  if (!f) return 0;
  uint32_t s = f.size();
  f.close();
  return s;
}

bool snfBegin() {
  fsOk = LittleFS.begin(true);   // true = format ถ้าเมานต์ไม่ได้
  Serial.printf("[SNF] LittleFS %s  ค้างส่ง %u bytes\n", fsOk ? "OK" : "FAIL", (unsigned)snfBacklogBytes());
  return fsOk;
}

uint32_t snfDropped() { return dropped; }

uint32_t snfBacklogBytes() {
  if (!fsOk) return 0;
  uint32_t s = dataSize(), off = readOffset();
  return s > off ? s - off : 0;
}

bool snfHasBacklog() { return snfBacklogBytes() > 0; }

bool snfAppend(const char* topic, const char* payload) {
  if (!fsOk) { dropped++; return false; }
  if (dataSize() >= SNF_MAX_BYTES) { dropped++; return false; }   // เต็ม: ทิ้งข้อความใหม่ เก็บของเก่าไว้
  File f = LittleFS.open(DATA_FILE, "a");
  if (!f) { dropped++; return false; }
  f.print(topic);
  f.print('\t');
  for (const char* p = payload; *p; p++) f.write((*p == '\n' || *p == '\r') ? ' ' : *p);
  f.print('\n');
  f.close();
  return true;
}

int snfFlush(SnfPublishFn publish, int maxLines) {
  if (!fsOk) return 0;
  File f = LittleFS.open(DATA_FILE, "r");
  if (!f) return 0;
  uint32_t off = readOffset();
  if (off >= f.size()) {   // ส่งครบแล้ว → ลบไฟล์
    f.close();
    LittleFS.remove(DATA_FILE);
    LittleFS.remove(OFF_FILE);
    return 0;
  }
  f.seek(off);
  static char line[600];
  int sent = 0;
  while (sent < maxLines && f.available()) {
    size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1);
    line[n] = '\0';
    uint32_t next = f.position();
    char* tab = strchr(line, '\t');
    if (tab) {
      *tab = '\0';
      if (!publish(line, tab + 1)) break;   // ส่งไม่ผ่าน → หยุด รอบหน้าค่อยลองใหม่
      sent++;
    }
    off = next;
  }
  bool done = off >= f.size();
  f.close();
  if (done) {
    LittleFS.remove(DATA_FILE);
    LittleFS.remove(OFF_FILE);
    Serial.println("[SNF] ส่งข้อมูลค้างครบแล้ว");
  } else {
    writeOffset(off);
  }
  return sent;
}
