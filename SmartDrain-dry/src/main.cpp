#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include "payload.h"
#include <esp_sleep.h>


uint8_t GATEWAY_MAC[] = {0x24, 0x6F, 0x28, 0xAA, 0xBB, 0xCC}; // DONT FORGET TO CHANGE THE ADDRESS !!!!! im crine

const char* NODE_ID = "node_01";
const unsigned long SEND_INTERVAL = 5000; //ms

// pins
const int flowSensorPin = 19;   // YF-S201 Yellow wire
const int rainAnalogPin = 34;   // Rain sensor AO
const int rainDigitalPin = 33;  // DO
const int trigPin = 5;          // HC-SR04 Trig
const int echoPin = 18;         // HC-SR04 Echo

// thresholds
const int rainThreshold = 2500; // below this = raining
const float SENSOR_TO_BOTTOM_CM = 30.0; // dist from top->bottom
const float TANK_DEPTH_CM = 28.0;
const float HIGH_PCT = 50.0; // "high" when dist above
const float GAP_PCT = 5.0; // clear below 45% incase it lags a bit

// time
const uint64_t SLEEP_US = 5ULL * 60ULL * 1000000ULL;
const unsigned long ACTIVE_INTERVAL = 5000; // send every 5s when active
const unsigned long CALM_MS = 60000; // stay awake for 60s after conditions met :)
const unsigned long SAMPLE_MS = 1000; // flow window

// survive deep sleep
RTC_DATA_ATTR float totalLiters = 0.0;
RTC_DATA_ATTR bool  waterHigh   = false; 


// flow sensor + state
volatile unsigned int pulseCount = 0;  // L/min
volatile bool sendDone = false;
unsigned long lastSend = 0;
unsigned long lastActiveSeen = 0;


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
  sendDone = true;
}

bool readAndSend(unsigned long elapsed, bool activeMode) {
  // flow
  noInterrupts();
  unsigned int pulses = pulseCount;
  pulseCount = 0;
  interrupts();

  float seconds = elapsed / 1000.0;
  float flowRate = (pulses / seconds) / 7.5; // L/min
  totalLiters += flowRate * (seconds / 60.0);

  // rain sensor
  int rainRaw = analogRead(rainAnalogPin);
  bool raining = (rainRaw < rainThreshold) || (digitalRead(rainDigitalPin) == LOW);

  // ultrasonic (water level with)
  float dist = getDistanceCm();
  float levelPct = -1; // -1% = unknown
  if (dist > 0) {
    float depth = SENSOR_TO_BOTTOM_CM - dist;
    levelPct = constrain(depth / TANK_DEPTH_CM * 100.00, 0.0, 100.0);

    if ( levelPct > HIGH_PCT) waterHigh = true;
    else if (levelPct < HIGH_PCT - GAP_PCT) waterHigh = false;
  }

  char distStr[12];
  if (dist < 0) snprintf(distStr, sizeof(distStr), "null"); // turns out strcpy flags false positive #ok
  else snprintf(distStr, sizeof(distStr), "%.1f", dist);
  

  // build JSON
  char payload[200];
  int len = snprintf(payload, sizeof(payload),
    "{\"node\":\"%s\",\"mode\":\"%s\",\"rain\":%s,\"rain_raw\":%d,"
    "\"water_high\":%s,\"distance_cm\":%s,\"flow_lpm\":%.2f,\"total_liters\":%.2f}",
    NODE_ID, activeMode ? "active" : "wake",
    raining ? "true" : "false", rainRaw,
    waterHigh ? "true" : "false", distStr, flowRate, totalLiters);

    Serial.println(payload);
    esp_now_send(GATEWAY_MAC, (uint8_t *)payload, len+1);

    return raining || waterHigh;
}

void goToSleep() {
  // last ESP_NOW packet sent
  unsigned long t = millis();
  while (!sendDone && millis() - t < 200) delay(1);

  esp_sleep_enable_timer_wakeup(SLEEP_US);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)rainDigitalPin, 0); // wake when DO LOW

  Serial.println("Going to deep sleep...");
  Serial.flush();
  esp_deep_sleep_start();
}

void setup() {
  Serial.begin(115200);

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  Serial.print("Wake cause: ");
  if(cause == ESP_SLEEP_WAKEUP_TIMER) Serial.println("timer (5 min)");
  else if(cause == ESP_SLEEP_WAKEUP_EXT0) Serial.println("rain sensor (EXT0)");
  else Serial.println("power-on / reset");

  // HC-SR04 ultrasonic
  pinMode(trigPin, OUTPUT);
  pinMode(echoPin, INPUT);

  // YF-S201 flow
  pinMode(flowSensorPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(flowSensorPin), countPulse, RISING);

  // WiFi -> setup again on every wake
  WiFi.mode(WIFI_STA);
  if(esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    goToSleep();
  }
  esp_now_register_send_cb(onSent);

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, GATEWAY_MAC, 6);
  peer.channel = 0;
  peer.encrypt = false;
  if(esp_now_add_peer(&peer) != ESP_OK){
    Serial.println("Failed to add gateway peer");
  }

  delay(SAMPLE_MS);
  bool active = readAndSend(SAMPLE_MS, false);

  lastSend = millis();
  lastActiveSeen = millis();

  if(!active) goToSleep();
}


void loop() {
  unsigned long now = millis();
  unsigned long elapsed = now - lastSend;
  if(elapsed < ACTIVE_INTERVAL) return;
  lastSend = now;

  bool active = readAndSend(elapsed, true);
  if(active) {
    lastActiveSeen = now;
  } else if (now - lastActiveSeen >= CALM_MS) {
    goToSleep(); // clear for 60s then resume the sleep cycle
  }
  
}