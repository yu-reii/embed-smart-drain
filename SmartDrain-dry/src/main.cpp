#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include "secrets.h"

const uint16_t MQTT_PORT = 1883;
const char* NODE_ID = "node-01";
const unsigned long PUBLISH_INTERVAL = 5000;  // ms

// pins
const int flowSensorPin = 19;   // YF-S201 Yellow wire
const int rainAnalogPin = 34;   // Rain sensor AO
const int trigPin = 5;          // HC-SR04 Trig
const int echoPin = 18;         // HC-SR04 Echo
const int rainThreshold = 2500; // below this = raining

// flow sensor + state
volatile unsigned int pulseCount = 0;
float flowRate = 0.0;                 // L/min
float totalLiters = 0.0;              // cumulative volume
unsigned long previousMillis = 0;
const unsigned long interval = 1000;  // update every 1 second
unsigned long lastPublish = 0;
unsigned long lastMqttTry = 0;

char topicData[48], topicStatus[48];
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

// Interrupt Service Routine (runs every time YF-S201 sends a pulse)
void IRAM_ATTR countPulse() {
  pulseCount++;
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

void connectMqtt(){
  if(mqtt.connected() || WiFi.status() != WL_CONNECTED) return;
  if(millis() - lastMqttTry < 5000) return;
  lastMqttTry = millis();

  Serial.print("Connecting to MQTT...");
  if(mqtt.connect(NODE_ID, topicStatus, 1, true, "offline")){
    Serial.println("OK");
    mqtt.publish(topicStatus, "online", true);
  } else {
    Serial.print("failed, state=");
    Serial.println(mqtt.state());
  }
}

void setup() {
  Serial.begin(115200);

  snprintf(topicData, sizeof(topicData), "sensors/%s/data", NODE_ID);
  snprintf(topicStatus, sizeof(topicStatus), "sensors/%s/status", NODE_ID);

  // HC-SR04 ultrasonic
  pinMode(trigPin, OUTPUT);
  pinMode(echoPin, INPUT);

  // YF-S201 flow
  pinMode(flowSensorPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(flowSensorPin), countPulse, RISING);

  // WiFi
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  lastPublish = millis();

  previousMillis = millis();
}

void loop() {
  connectMqtt();
  mqtt.loop();


  unsigned long now = millis();
  unsigned long elapsed = now - previousMillis;
  if(elapsed < PUBLISH_INTERVAL) return;
  lastPublish = now;

  // flow
  noInterrupts();
  unsigned int pulses = pulseCount;
  pulseCount = 0;
  interrupts();
  float seconds = elapsed / 1000.0;
  float flowRate = (pulses / seconds) / 7.5; // L/min
  totalLiters += flowRate * (seconds / 60.0);

  // rain sensor
  int rain_raw = analogRead(rainAnalogPin);
  bool isRaining = (rain_raw < rainThreshold);

  // ultrasonic
  float distanceCm = getDistanceCm();
  char distStr[12];
  if(distanceCm < 0) strcpy(distStr, "null");
  else snprintf(distStr, sizeof(distStr), "%.1f", distanceCm);

  // build JSON
  char payload[160];
  snprintf(payload, sizeof(payload),
    "{\"rain\":%s,\"rain_raw\":%d,\"distance_cm\":%s,\"flow_lpm\":%.2f,\"total_liters\":%.2f}",
    isRaining ? "true" : "false", rain_raw, distStr, flowRate, totalLiters);

  // report + send mqtt
  Serial.println(payload);
  if(mqtt.connected()) mqtt.publish(topicData, payload);
}