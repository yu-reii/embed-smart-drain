#include<Arduino.h>

// define pins
const int trigPin = 5;         // HC-SR04 Trig
const int echoPin = 18;        // HC-SR04 Echo

// trigger HC-SR04 and return distance in cm
float getDistanceCm() {
  digitalWrite(trigPin, LOW);
  delayMicroseconds(2);
  digitalWrite(trigPin, HIGH);
  delayMicroseconds(10);
  digitalWrite(trigPin, LOW);

  long duration = pulseIn(echoPin, HIGH, 24000); // around 4 meters
  Serial.print("Raw duration (us): ");
  Serial.println(duration);

  delay(100);

  if (duration == 0) {
    return -1.0; // no echo received
  }
  
  // Speed of sound is ~0.0343 cm/microsec; divide by 2 for round-trip
  return (duration * 0.0343) / 2.0;
}

void setup() {
  Serial.begin(115200);

  // HC-SR04
  pinMode(trigPin, OUTPUT);
  pinMode(echoPin, INPUT);
}

void loop() {
  float distanceCm = getDistanceCm();
  Serial.print("Distance: ");
  if (distanceCm < 0) {
      Serial.println("Out of range");
  } else {
      Serial.print(distanceCm, 1);
      Serial.println(" cm");
  }
  delay(1000);
}