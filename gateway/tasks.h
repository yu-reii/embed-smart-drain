#pragma once
#include "app.h"

void sensorTask(void* arg);    // Task 1: ESP-NOW + BME280
void controlTask(void* arg);   // Task 2: AI + state machine + actuators
void controlRestoreAtBoot();   // กู้คืนสถานะจาก NVS แล้วสั่ง actuator ทันที
SysState persistedState();
uint32_t bootCount();
