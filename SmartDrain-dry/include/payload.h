#pragma once
#include <stdint.h>

typedef struct {
  bool  raining;
  int   rainRaw;
  float distanceCm;   // -1 = out of range
  float flowLpm;
  float totalLiters;
} SensorData;