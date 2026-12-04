#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include "payload.h"

uint8_t GATEWAY_MAC[] = {0x24, 0x6F, 0x28, 0xAA, 0xBB, 0xCC}; // DONT FORGET TO CHANGE THE ADDRESS !!!!! im crine

const char* NODE_ID = "node_01";
const unsigned long SEND_INTERVAL = 5000; //ms

// pins
const int flowSensorPin = 19;   // YF-S201 Yellow wire
const int rainAnalogPin = 34;   // Rain sensor AO
const int trigPin = 5;          // HC-SR04 Trig
const int echoPin = 18;         // HC-SR04 Echo
const int rainThreshold = 2500; // below this = raining

// flow sensor + state
volatile unsigned int pulseCount = 0;  // L/min
float totalLiters = 0.0;              // cumulative volume
unsigned long lastSend = 0;

char topicData[48], topicStatus[48];
WiFiClient wifiClient;

// Interrupt Service Routine (runs every time YF-S201 sends a pulse)
void IRAM_ATTR countPulse() {
  pulseCount = pulseCount + 1;
}

// trigger HC-SR04 and return distance in cm (-1 if no echo)
float getDistanceCm() {
  digitalWrite(trigPin, LOW);
  delayMicroseconds(2);
  digitalWrite(trigPin, HIGH);
  delayMicroseconds(10);
  digitalWrite(trigPin, LOW);

  long duration = pulseIn(echoPin, HIGH, 24000); // ~4 m max
  if (duration == 0) {
    return -1.0; // no echo received
  }
  // speed of sound ~0.0343 cm/us; divide by 2 for round trip
  return (duration * 0.0343) / 2.0;
}

// delivery report
void onSent(const wifi_tx_info_t *info, esp_now_send_status_t status) {
  Serial.println(status == ESP_NOW_SEND_SUCCESS ? "Delivered" : "Delivery failed");
}

void setup() {
  Serial.begin(115200);

  // snprintf(topicData, sizeof(topicData), "sensors/%s/data", NODE_ID);
  // snprintf(topicStatus, sizeof(topicStatus), "sensors/%s/status", NODE_ID);

  // HC-SR04 ultrasonic
  pinMode(trigPin, OUTPUT);
  pinMode(echoPin, INPUT);

  // YF-S201 flow
  pinMode(flowSensorPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(flowSensorPin), countPulse, RISING);

  // WiFi
  WiFi.mode(WIFI_STA);
  if(esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    return;
  }
  esp_now_register_send_cb(onSent);

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, GATEWAY_MAC, 6);
  peer.channel = 0;
  peer.encrypt = false;
  if(esp_now_add_peer(&peer) != ESP_OK){
    Serial.println("Failed to add gateway peer");
  }

  lastSend = millis();
}


void loop() {
  unsigned long now = millis();
  unsigned long elapsed = now - lastSend;
  if(elapsed < SEND_INTERVAL) return;
  lastSend = now;

  // flow
  noInterrupts();
  unsigned int pulses = pulseCount;
  pulseCount = 0;
  interrupts();

  float seconds = elapsed / 1000.0;
  float flowRate = (pulses / seconds) / 7.5; // L/min
  totalLiters += flowRate * (seconds / 60.0);

  // SensorData data;
  // rain sensor
  int rainRaw = analogRead(rainAnalogPin);
  bool raining = (rainRaw < rainThreshold);

  // ultrasonic
  float dist = getDistanceCm();
  char distStr[12];
  if (dist < 0) snprintf(distStr, sizeof(distStr), "null"); // turns out strcpy flags false positive #ok
  else snprintf(distStr, sizeof(distStr), "%.1f", dist);
  
  //flow
  // data.flowLpm = flowRate;
  // data.totalLiters = totalLiters;

  //send data (raw) in case the gateway wants to convert by itself TT
  // esp_err_t r = esp_now_send(GATEWAY_MAC, (uint8_t *)&data, sizeof(data));
  // if(r != ESP_OK) Serial.println("Send error");

  // build JSON
  char payload[200];
  int len = snprintf(payload, sizeof(payload),
    "{\"node\":\"%s\",\"rain\":%s,\"rain_raw\":%d,\"distance_cm\":%s,\"flow_lpm\":%.2f,\"total_liters\":%.2f}",
    NODE_ID, raining ? "true" : "false", rainRaw, distStr, flowRate, totalLiters);

    Serial.println(payload);
    esp_now_send(GATEWAY_MAC, (uint8_t *)payload, len+1);
}