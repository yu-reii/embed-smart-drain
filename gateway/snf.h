#pragma once
// Store-and-Forward บน LittleFS
#include "app.h"

typedef bool (*SnfPublishFn)(const char* topic, const char* payload);

bool     snfBegin();
bool     snfAppend(const char* topic, const char* payload);
bool     snfHasBacklog();
// ส่งข้อมูลค้างทีละไม่เกิน maxLines บรรทัด คืนจำนวนที่ส่งสำเร็จ
int      snfFlush(SnfPublishFn publish, int maxLines);
uint32_t snfBacklogBytes();
uint32_t snfDropped();
