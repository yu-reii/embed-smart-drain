#include<Arduino.h>
// define pins
const int rainAnalogPin = 34;  // Rain sensor AO
const int rainDigitalPin = 23;  // Rain sensor DO
const int rainThreshold = 2500;

void setup() {
  Serial.begin(115200);

  // rain sensor
  pinMode(rainDigitalPin, INPUT);

}

void loop() {
  int rainAnalog = analogRead(rainAnalogPin);
  bool isRaining = (rainAnalog < rainThreshold);

  Serial.print("Rain: ");
  Serial.print(isRaining ? "YES" : "NO ");
  Serial.print(" | Raw: ");
  Serial.println(rainAnalog);
  
  delay(1000);
}

