#include <Arduino.h>

// define pins
const int flowSensorPin = 19;   // YF-S201 Yellow wire
const int rainAnalogPin = 34;   // Rain sensor AO
const int trigPin = 5;          // HC-SR04 Trig
const int echoPin = 18;         // HC-SR04 Echo

const int rainThreshold = 2500; // below this = raining

// flow sensor
volatile unsigned int pulseCount = 0;
float flowRate = 0.0;                 // L/min
float totalLiters = 0.0;              // cumulative volume
unsigned long previousMillis = 0;
const unsigned long interval = 1000;  // update every 1 second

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

void setup() {
  Serial.begin(115200);

  // HC-SR04 ultrasonic
  pinMode(trigPin, OUTPUT);
  pinMode(echoPin, INPUT);

  // YF-S201 flow
  pinMode(flowSensorPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(flowSensorPin), countPulse, RISING);

  previousMillis = millis();
}

void loop() {
  unsigned long now = millis();
  unsigned long elapsed = now - previousMillis;

  if (elapsed >= interval) { // every 1 sec
    // flow sensor
    noInterrupts();
    unsigned int pulses = pulseCount;
    pulseCount = 0;
    interrupts();
    previousMillis = now;

    float seconds = elapsed / 1000.0;
    flowRate = (pulses / seconds) / 7.5; // L/min
    totalLiters += flowRate * (seconds / 60.0);

    // rain sensor
    int rainAnalog = analogRead(rainAnalogPin);
    bool isRaining = (rainAnalog < rainThreshold);

    // ultrasonic
    float distanceCm = getDistanceCm();

    // report
    Serial.print("Rain: ");
    Serial.print(isRaining ? "YES" : "NO ");
    Serial.print(" (Raw: ");
    Serial.print(rainAnalog);
    Serial.print(") | Distance: ");
    if (distanceCm < 0) {
      Serial.print("Out of range");
    } else {
      Serial.print(distanceCm, 1);
      Serial.print(" cm");
    }
    Serial.print(" | Flow: ");
    Serial.print(flowRate, 2);
    Serial.print(" L/min (Total: ");
    Serial.print(totalLiters, 2);
    Serial.println(" L)");
  }
}