#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <esp_wifi.h>

uint8_t GATEWAY_MAC[] = {0x20, 0x50, 0x0D, 0x8D, 0x1D, 0x08}; // DONT FORGET TO CHANGE THE ADDRESS !!!!! im crine

const bool TEST_MODE = true; // test without going to sleep
const uint8_t ESPNOW_CHANNEL = 1;

const char* NODE_ID = "N1";

// pins
const int flowSensorPin = 19;   // YF-S201 Yellow wire
const int rainAnalogPin = 34;   // Rain sensor AO
const int rainDigitalPin = 33;  // Rain sensor DO
const int trigPin = 5;          // HC-SR04 Trig
const int echoPin = 18;         // HC-SR04 Echo
const int valvePin = 13;
const int ldrPin = 35;
const int pumpPin = 16;

// valve + pump
const float WATER_HIGH_CM = 9.0;
const float WATER_HIGH_CLEAR_CM = 11.0;
const uint16_t VALVE_MAX_S = 60;

const unsigned long VALVE_HOLD_MS = 20000;
const uint16_t PUMP_MAX_S = 120;
const unsigned long PUMP_CHECK_MS = 8500; // flow check window
const unsigned long PUMP_MIN_PULSES = 2; // set really really low because the system uses the wrong type of solenoid valve (not enough water pressure)

// thresholds
const int rainThreshold = 2500; // below this = raining

// time
const uint64_t SLEEP_US = 5ULL * 60ULL * 1000000ULL;
const unsigned long ACTIVE_INTERVAL = 5000; // send every 5s when active
const unsigned long CALM_MS = 60000; // stay awake for 60s after conditions met :)
const unsigned long SAMPLE_MS = 1000; // flow window

const int BACKLOG_MAX = 5;

// survive deep sleep
RTC_DATA_ATTR float totalLiters = 0.0;
RTC_DATA_ATTR uint32_t seq = 0;
RTC_DATA_ATTR char backlog[BACKLOG_MAX][250];
RTC_DATA_ATTR uint8_t backlogCount = 0;
RTC_DATA_ATTR uint8_t noEchoCount = 0;

RTC_DATA_ATTR bool waterHigh = false;
RTC_DATA_ATTR uint32_t lastCmdId = 0;

bool valveOpen = false;
unsigned long valveOpenedAt = 0;
unsigned long valveDuration = 0;

bool pumpOn = false;
bool pumpFault = false;
unsigned long pumpStartedAt = 0;
unsigned long pumpDuration = 0;
unsigned long pumpCheckAt = 0;
unsigned long pumpCheckPulses = 0;
volatile unsigned long totalPulses = 0;

volatile bool cmdReady = false;
char cmdBuff[128];

// latency
unsigned long lastSendUs = 0;
uint32_t lastSentSeq = 0;
volatile unsigned long rxUs = 0;

// globals
uint32_t tReadUs = 0, tSendUs = 0, latSeq = 0;
volatile uint32_t tAckUs = 0;


// flow sensor + state
volatile unsigned int pulseCount = 0;  // L/min
volatile bool sendDone = false;
volatile bool sendOk = false;
unsigned long lastSend = 0;
unsigned long lastActiveSeen = 0;
volatile uint32_t appAckSeq = 0;

const char* resetReasonText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_EXT:       return "EN pin / external reset";
    case ESP_RST_SW:        return "software reset";
    case ESP_RST_PANIC:     return "crash (panic)";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "other watchdog";
    case ESP_RST_DEEPSLEEP: return "wake from deep sleep";
    case ESP_RST_BROWNOUT:  return "BROWNOUT (supply dipped)";
    default:                return "unknown";
  }
}


// Interrupt Service Routine (runs every time YF-S201 sends a pulse)
void IRAM_ATTR countPulse() {
  pulseCount = pulseCount + 1;
  totalPulses = totalPulses + 1;
}

int readLight(){
  long sum = 0;
  for(int i=0; i<8; i++){         //avg from 8 samples
    sum+= analogRead(ldrPin);
    delay(2);
  }
  return sum/8;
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
  sendOk = (status == ESP_NOW_SEND_SUCCESS);
  Serial.println(status == ESP_NOW_SEND_SUCCESS ? "Delivered" : "Delivery failed");
  sendDone = true;
  tAckUs = micros();
}

static uint32_t seqOf(const char* msg) {
  const char* s = strstr(msg, "\"seq\":");
  return s ? strtoul(s + 6, NULL, 10) : 0;
}

bool sendWithRetry(const char* msg, size_t len) {
  uint32_t mySeq = seqOf(msg);
  for (int attempt = 0; attempt < 3; attempt++) {
    sendDone = false;
    sendOk = false;
    if (esp_now_send(GATEWAY_MAC, (const uint8_t*)msg, len + 1) == ESP_OK) {
      unsigned long t = millis();
      while (millis() - t < 150) {
        if (appAckSeq == mySeq) return true;     // the CAM answered: it has the message
        if (sendDone && sendOk) return true;     // radio ACK
        delay(1);
      }
    }
    delay(50 * (attempt + 1));
  }
  return false;
}


void dropOldest(){
  if(backlogCount == 0) return;
  for(int i = 1; i< backlogCount && i < BACKLOG_MAX; i++){
    memcpy(backlog[i-1], backlog[i], sizeof(backlog[i])); // 1 row
  }
  backlogCount--;
}

void queueMessage(const char* msg) {
  if(backlogCount >= BACKLOG_MAX) { // drop oldest
    dropOldest();
  }
  snprintf(backlog[backlogCount], sizeof(backlog[0]), "%s", msg);
  backlogCount++;
}

void flushBacklog() {
  while (backlogCount > 0) {
    size_t n = strnlen(backlog[0], sizeof(backlog[0]));
    if (n < sizeof(backlog[0])) {                       // properly terminated
      if (!sendWithRetry(backlog[0], n)) return;        // gateway still down
    }                                                   
    dropOldest();
  }
}

void setValve(bool open) {
  digitalWrite(valvePin, open ? HIGH : LOW); // high = on
  Serial.println(open ? "Valve ON" : "Valve OFF"); 
  if (open && !valveOpen) valveOpenedAt = millis();
  valveOpen = open;
}

void setPump(bool on){
  digitalWrite(pumpPin, on? HIGH : LOW);
  Serial.println(on ? "Pump ON" : "Pump OFF");
  if(on && !pumpOn){
    pumpStartedAt = millis();
    pumpCheckAt = millis();
    pumpCheckPulses = totalPulses;
  }
  pumpOn = on;
}


void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  rxUs = micros();
  if (memcmp(info->src_addr, GATEWAY_MAC, 6) != 0) return;
  if (len <= 0 || len >= (int)sizeof(cmdBuff)) return;
  char tmp[128];
  memcpy(tmp, data, len);
  tmp[len] = '\0';
  const char* a = strstr(tmp, "\"ack\":");
  if (a) appAckSeq = strtoul(a + 6, NULL, 10);
  if (cmdReady) return;
  memcpy(cmdBuff, tmp, len + 1);
  cmdReady = true;
}

void handleCommand() {
  if(!cmdReady) return;
  Serial.printf("Command: %s\n", cmdBuff); 
  const char* a = strstr(cmdBuff, "\"ack\":");
  if (a && lastSendUs != 0) {
    uint32_t ackSeq = strtoul(a + 6, NULL, 10);
    if (ackSeq == lastSentSeq) {
    unsigned long rtt = rxUs - lastSendUs;
      Serial.printf("RTT,%lu,%lu\n", (unsigned long)ackSeq, rtt);   // CSV: seq, microseconds
      lastSendUs = 0;                                               // count each reply once
    }
  }
  uint32_t id = 0;
  int valveSec = -1, pumpSec = -1;
  const char* p = strstr(cmdBuff, "\"cmd_id\":");
  if (p) id = strtoul(p+9, NULL, 10);
  p = strstr(cmdBuff, "\"valve_open_s\":");
  if (p) valveSec = atoi(p+15);
  p = strstr(cmdBuff, "\"pump_on_s\":");
  if (p) pumpSec = atoi(p+12);

  if (id != 0 && id != lastCmdId) {
    lastCmdId = id;

    if(valveSec == 0){ // close
      setValve(false);
    } else if(valveSec > 0) {          // no waterHigh check: the CAM decides
      if(valveSec > VALVE_MAX_S) valveSec = VALVE_MAX_S;
      valveDuration = valveSec * 1000UL;
      setValve(true);
    }

    if(pumpSec == 0){ // close
      setPump(false);
    } else if(pumpSec > 0) {
      if(pumpSec > PUMP_MAX_S) pumpSec = PUMP_MAX_S;
      pumpFault = false;  // reset
      pumpDuration = pumpSec * 1000UL;
      setPump(true);
    }
  }
  uint32_t tRelayUs = micros();
  Serial.printf("[LAT] seq=%lu read->send=%lu us  send->radioAck=%lu us  read->relay=%lu us\n",
              (unsigned long)latSeq, tSendUs - tReadUs, tAckUs - tSendUs, tRelayUs - tReadUs);
  latSeq = 0;   // print once per message
  cmdReady = false;
}

void listenWindow(unsigned long ms) {
  unsigned long t = millis();
  while(millis() - t < ms && !cmdReady) delay(5);
  handleCommand();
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

  // light sensor
  // int lightRaw = readLight();
  bool isBright = (digitalRead(ldrPin) == LOW);

  if (dist > 0) {
    noEchoCount = 0;
    if (dist <= WATER_HIGH_CM) waterHigh = true;
    else if (dist >= WATER_HIGH_CLEAR_CM) waterHigh = false;
  } else if (noEchoCount < 255) {
    noEchoCount++;
  }
  bool levelKnown = (noEchoCount < 3);     // three misses in a row = we no longer know
  const char* whStr = levelKnown ? (waterHigh ? "true" : "false") : "null";

  tReadUs = micros();
  

  char distStr[12];
  if (dist < 0) snprintf(distStr, sizeof(distStr), "null"); // turns out strcpy flags false positive #ok
  else snprintf(distStr, sizeof(distStr), "%.1f", dist);
  
  seq++; // check sequence

  // build JSON
  char payload[250];
  int len = snprintf(payload, sizeof(payload),
    "{\"node_id\":\"%s\",\"seq\":%lu,\"mode\":\"%s\",\"rain\":%s,\"rain_raw\":%d,"
    "\"water_high\":%s,\"valve\":%s,\"pump\":%d,\"distance_cm\":%s,\"flow_lpm\":%.2f,"
    "\"total_liters\":%.2f,\"light\":%d,\"ack\":%lu}",
    NODE_ID, (unsigned long)seq, activeMode ? "active" : "wake",
    raining ? "true" : "false", rainRaw,
    whStr, valveOpen ? "true" : "false", pumpFault ? 2 : (pumpOn ? 1:0),
    distStr, flowRate, totalLiters, isBright, (unsigned long)lastCmdId);

    if (len < 0 || len >= (int)sizeof(payload)) {
      Serial.println("Payload too long, truncated");
      len = sizeof(payload) - 1;
    }

    

    Serial.println(payload);
    flushBacklog();
    lastSendUs = micros();
    lastSentSeq = seq;
    tSendUs = micros();  latSeq = seq;
    bool sent = (backlogCount == 0) && sendWithRetry(payload, len);
    if (!sent) queueMessage(payload);
    else listenWindow(300); // CAM reply

    return raining || waterHigh || valveOpen || pumpOn;
}

void goToSleep() {

  if(TEST_MODE) return;

  setValve(false); // close valve before sleep
  gpio_hold_en((gpio_num_t)valvePin);
  gpio_deep_sleep_hold_en();

  setPump(false);
  gpio_hold_en((gpio_num_t)pumpPin);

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
  delay(300);
  Serial.printf("Reset reason: %s\n", resetReasonText(esp_reset_reason()));

  if(backlogCount > BACKLOG_MAX) backlogCount = 0;

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  Serial.print("Wake cause: ");
  if(cause == ESP_SLEEP_WAKEUP_TIMER) Serial.println("timer (5 min)");
  else if(cause == ESP_SLEEP_WAKEUP_EXT0) Serial.println("rain sensor (EXT0)");
  else Serial.println("power-on / reset");


  // HC-SR04 ultrasonic
  pinMode(trigPin, OUTPUT);
  pinMode(echoPin, INPUT);

  //rain sensor
  pinMode(rainDigitalPin, INPUT);

  // ldr
  pinMode(ldrPin, INPUT);

  // YF-S201 flow
  pinMode(flowSensorPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(flowSensorPin), countPulse, RISING);

  // valve
  gpio_hold_dis((gpio_num_t)valvePin);
  digitalWrite(valvePin, LOW);
  pinMode(valvePin, OUTPUT);

  // pump
  gpio_hold_dis((gpio_num_t)pumpPin);
  digitalWrite(pumpPin, LOW);
  pinMode(pumpPin, OUTPUT);

  // WiFi -> setup again on every wake
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  Serial.print("Channel: ");
  Serial.println(WiFi.channel());

  if(esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    goToSleep();
  }
  esp_now_register_send_cb(onSent);
  esp_now_register_recv_cb(onReceive);

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, GATEWAY_MAC, 6);
  peer.channel = ESPNOW_CHANNEL;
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
  // Serial.printf("DO=%d  AO=%d\n", digitalRead(rainDigitalPin), analogRead(rainAnalogPin));
  // delay(500);

  unsigned long now = millis();
  unsigned long elapsed = now - lastSend;
  
  handleCommand();
  if(valveOpen && millis()-valveOpenedAt >= valveDuration) setValve(false);

  if(pumpOn){
    if(millis() - pumpStartedAt >= pumpDuration) {            // time's up
      setPump(false);
    } else if(millis() - pumpCheckAt >= PUMP_CHECK_MS){       // run too long
      if(totalPulses - pumpCheckPulses < PUMP_MIN_PULSES) {   // no water moving!!!! danger
        setPump(false);
        pumpFault = true;
        Serial.println("Pump stopped: no flow");
      } else {
        pumpCheckAt = millis();                               // flow ok, new check window
        pumpCheckPulses = totalPulses;
      }
    }
  }

  if(elapsed < ACTIVE_INTERVAL) return;
  lastSend = now;

  bool active = readAndSend(elapsed, true);
  if(active) {
    lastActiveSeen = now;
  } else if (now - lastActiveSeen >= CALM_MS) {
    goToSleep(); // clear for 60s then resume the sleep cycle
  }
  
}