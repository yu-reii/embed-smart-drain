#include<Arduino.h>
const int flowSensorPin = 19;

volatile unsigned int pulseCount = 0;

float flowRate = 0.0;
float totalLiters = 0.0;
unsigned long previousMillis = 0;
const unsigned long interval = 1000;

void IRAM_ATTR countPulse() {
  pulseCount++;
}

void setup() {
  Serial.begin(115200);
  pinMode(flowSensorPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(flowSensorPin), countPulse, RISING);
  previousMillis = millis();
}

void loop() {
  unsigned long now = millis();
  unsigned long elapsed = now - previousMillis;

  if (elapsed >= interval) { //every second
    noInterrupts();
    unsigned int pulses = pulseCount;
    pulseCount = 0;
    interrupts();
    previousMillis = now;

    float seconds = elapsed / 1000.0;
    flowRate = (pulses / seconds) / 7.5;      // L/min
    totalLiters += flowRate * (seconds / 60.0);

    Serial.print("Flow: ");
    Serial.print(flowRate, 2);
    Serial.print(" L/min (Total: ");
    Serial.print(totalLiters, 2);
    Serial.println(" L)");
  }
}