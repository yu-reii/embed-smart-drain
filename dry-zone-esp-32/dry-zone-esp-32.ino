// define pins
const int flowSensorPin = 19;   // YF-S201 Yellow wire 
const int rainAnalogPin = 34;  // Rain sensor AO
const int rainDigitalPin = 23;  // Rain sensor DO
const int trigPin = 5;         // HC-SR04 Trig
const int echoPin = 18;        // HC-SR04 Echo

// flow sensor
volatile unsigned int pulseCount = 0; // 'volatile' because it changes inside an interrupt
float flowRate = 0.0;                 // Liters per minute (L/min)
float totalLiters = 0.0;              // Cumulative volume
unsigned long previousMillis = 0;
const unsigned long interval = 1000;  // Update every 1 second

// Interrupt Service Routine (runs every time YF-S201 sends a pulse)
void countPulse() {
  pulseCount++;
}

void setup() {
  Serial.begin(9600);

  // rain sensor
  pinMode(rainDigitalPin, INPUT);

  // HC-SR04
  pinMode(trigPin, OUTPUT);
  pinMode(echoPin, INPUT);

  // YF-S201
  pinMode(flowSensorPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(flowSensorPin), countPulse, RISING);
}

void loop() {
  unsigned long currentMillis = millis();

  // Run sensor readings every 1000ms (1 second) without blocking pulse counting
  if (currentMillis - previousMillis >= interval) {
    
    // calculate water flow
    detachInterrupt(digitalPinToInterrupt(flowSensorPin)); // Pause interrupt briefly for safe math
    
    // YF-S201 datasheet formula: Frequency (Hz) = 7.5 * Flow rate (L/min)
    flowRate = (pulseCount / 7.5); 
    totalLiters += (flowRate / 60.0); // Add liters passed during this 1-second interval
    
    pulseCount = 0; // Reset counter for the next second
    attachInterrupt(digitalPinToInterrupt(flowSensorPin), countPulse, RISING); // Resume interrupt

    // rain sensor
    int rainAnalog = analogRead(rainAnalogPin);
    bool isRaining = (digitalRead(rainDigitalPin) == LOW);

    // read ultrasonic HC-SR04
    float distanceCm = getDistanceCm();

    // report to serial monitor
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

    previousMillis = currentMillis;
  }
}

// trigger HC-SR04 and return distance in cm
float getDistanceCm() {
  digitalWrite(trigPin, LOW);
  delayMicroseconds(2);
  digitalWrite(trigPin, HIGH);
  delayMicroseconds(10);
  digitalWrite(trigPin, LOW);

  // pulseIn with a 30,000 microsecond timeout (~5 meters max) so it never freezes the code
  long duration = pulseIn(echoPin, HIGH, 30000);
  
  if (duration == 0) {
    return -1.0; // Return -1 if no echo received
  }
  
  // Speed of sound is ~0.0343 cm/us; divide by 2 for round-trip
  return (duration * 0.0343) / 2.0;
}