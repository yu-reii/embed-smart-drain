# Gateway — Smart Flood Gate (ESP32-CAM AI-Thinker / ESP32-S3)

โค้ดคอมไพล์ผ่านแล้วกับ **ESP32 Arduino core 3.1.1** ทั้งบอร์ด **AI Thinker ESP32-CAM** (ค่าเริ่มต้น) และ ESP32-S3 ทั้งโหมดจำลอง AI และโหมดใช้โมเดล Edge Impulse
ใช้คู่กับ `NodeFirmware` (ฝั่ง Sensor Node) ได้ทันที — รูปแบบ JSON และ ACK ตรงกัน
ยังไม่ได้ทดสอบบนบอร์ดจริง — ค่ามุม servo, เกณฑ์ระดับน้ำ และขา GPIO ต้องปรับตามหุ่นจำลองจริง

## ไฟล์

| ไฟล์ | หน้าที่ |
|---|---|
| `config.h` | **ค่าที่ต้องแก้ทั้งหมด** — WiFi, NETPIE, Discord/LINE, ขา GPIO, เกณฑ์ระดับน้ำ, มุม servo |
| `Gateway.ino` | `setup()` สร้างคิว + 3 Tasks, คำสั่งทดสอบผ่าน Serial |
| `tasks.cpp` | Task 1 (ESP-NOW + BME280) และ Task 2 (AI + state machine + actuator) |
| `cloud.cpp` | Task 3 (WiFi, MQTT NETPIE, Store-and-Forward, Discord, LINE) |
| `espnow_link.cpp` | รับ ESP-NOW, ตรวจ JSON/node_id/seq, ส่ง ACK, นับ PDR |
| `camera_ai.cpp` | กล้อง OV2640 + Edge Impulse inference |
| `control.cpp` | State machine ปกติ/เฝ้าระวัง/วิกฤต (ไม่พึ่ง Arduino — ทดสอบบนคอมได้) |
| `actuators.cpp` | Servo ประตู 0/50/100%, Servo หน้าปัด, ปั๊มผ่าน Relay/MOSFET |
| `snf.cpp` | Store-and-Forward บน LittleFS |
| `system.cpp` | คิว, เวลา NTP, watchdog |
| `../NodeSimulator/` | ESP32 อีกตัวจำลอง Node — ใช้ทดสอบ Gateway ก่อน Node จริงเสร็จ |

## ตรงกับงานที่ได้รับมอบหมาย

| งาน | อยู่ที่ไหน |
|---|---|
| กล้อง OV2640 (PSRAM) + BME280 I2C | `camera_ai.cpp` `cameraInit()`, `tasks.cpp` `bmeTick()` |
| รับ ESP-NOW + parse JSON + ตรวจ seq และ node_id | `espnow_link.cpp` `parseNodePacket()` `updateSeqStats()` |
| FreeRTOS 3 Tasks + Queue | `Gateway.ino` `setup()` — คิว `qRaw → qReading → qCloud/qAlert`, `qCmd` |
| NETPIE MQTT แยก topic ตาม node_id | `@msg/raw/<node_id>` ใน `tasks.cpp` `handleRaw()` |
| ACK + Packet Delivery Rate | `sendAck()`, `NodeStats::pdr()`, ส่งทุก 1 นาทีที่ `@msg/gw/pdr` |
| Servo ประตู 0/50/100% + ปั๊ม | `actuators.cpp`, สั่ง manual ได้ทาง `@msg/gw/cmd` |
| Edge Impulse + closed-loop (น้ำสูง + ขยะ ≥ 70%) | `camera_ai.cpp` + `control.cpp` + `flowCheck()` |
| Servo Dial + state machine | `setDial()`, `Controller::step()` |
| Store-and-Forward LittleFS | `snf.cpp` |
| Watchdog + กู้คืนหลังไฟดับ/ค้าง | `wdtSetup()` (30 วิ ค้าง = รีบูต), สถานะเก็บใน NVS แล้ว `controlRestoreAtBoot()` สั่งประตูกลับตำแหน่งเดิมทันที |

## ติดตั้ง

1. Arduino IDE 2.x → Boards Manager → ติดตั้ง **esp32 by Espressif** (เวอร์ชัน 3.x)
2. Library Manager ติดตั้ง: **ArduinoJson** (v7), **PubSubClient**, **ESP32Servo**, **Adafruit BME280 Library** (จะถาม Adafruit Unified Sensor / BusIO ให้กด Install all)
3. Tools (ESP32-CAM):
   - Board: `AI Thinker ESP32-CAM`
   - Partition Scheme: `Huge APP (3MB No OTA/1MB SPIFFS)`
   - Upload Speed: `115200`
   - (ถ้าใช้ ESP32-S3: Board `ESP32S3 Dev Module`, PSRAM `OPI PSRAM` และเปลี่ยนบอร์ดใน `config.h`)

### ต่อสาย ESP32-CAM (AI-Thinker)

| อุปกรณ์ | ขา ESP32-CAM | หมายเหตุ |
|---|---|---|
| BME280 SDA / SCL | IO14 / IO15 | VCC ต่อ 3.3V |
| Servo ประตู MG996R (สัญญาณ) | IO12 | ไฟเลี้ยง 5V จาก MP1584EN แยก |
| Servo หน้าปัด SG90 (สัญญาณ) | IO2 | |
| Relay/MOSFET ปั๊ม (IN) | IO13 | |
| GND | GND | ทุกอุปกรณ์ต่อ GND ร่วมกัน |

- ห้ามใส่ microSD card (ขา 2, 12–15 ใช้ร่วมกับช่อง SD)
- ขา IO12 ห้ามถูกดึงเป็น HIGH ตอนบูต (บอร์ดจะบูตไม่ขึ้น) จึงใช้กับสายสัญญาณ servo เท่านั้น
- ถ้าอัปโหลดไม่ผ่านตอนต่ออุปกรณ์อยู่ ให้ถอดสายที่ IO2 / IO12 ออกก่อน แล้วค่อยเสียบกลับ
4. แก้ `config.h` แล้วอัปโหลด เปิด Serial Monitor 115200 จะเห็น **MAC ของ Gateway** — เอาไปใส่ที่ Node

### เปิดใช้โมเดล Edge Impulse
1. Edge Impulse → Deployment → **Arduino library** → Build → ได้ไฟล์ .zip
2. Arduino IDE → Sketch → Include Library → Add .ZIP Library
3. `config.h`: ตั้ง `USE_EDGE_IMPULSE 1` และแก้ `EI_INCLUDE_FILE` ให้ตรงชื่อไฟล์ `<ชื่อโปรเจค>_inferencing.h`
4. ตั้ง `AI_CLOG_LABEL` ให้ตรงชื่อคลาสตอนเทรน (ถ้าใช้ FOMO โค้ดจะคิด % พื้นที่ที่เจอขยะให้เอง)

ถ้าคอมไพล์ไลบรารี Edge Impulse แล้ว error ให้ลองลดเวอร์ชัน esp32 core ลง

## ข้อตกลงกับคนทำ Node (สำคัญ)

**Node ส่ง** (JSON บรรทัดเดียว ไม่มีเว้นวรรค ≤ 250 ไบต์):
```json
{"node_id":"N1","seq":57,"mode":"active","rain":1,"rain_raw":1850,"distance_cm":12.4,"level_cm":2.6,"flow_lpm":3.20,"total_liters":18.75}
```
| ช่อง | จำเป็น | ความหมาย |
|---|---|---|
| `node_id` | ✓ | ต้องอยู่ใน `ALLOWED_NODES` |
| `seq` | ✓ | จำนวนเต็ม เพิ่มทีละ 1 (ส่งซ้ำใช้เลขเดิม) — ใช้ตรวจแพ็กเก็ตหาย/ซ้ำ และนับ PDR |
| `level_cm` | ✓ | **ความสูงน้ำ** = ความสูงติดตั้ง − `distance_cm` |
| `flow_lpm` | แนะนำ | ใช้ตรวจ closed-loop หลังเปิดประตู |
| `rain` | | 1/0 (true/false ก็รับได้) |
| `distance_cm`, `rain_raw`, `total_liters`, `mode` | | ส่งต่อขึ้น Cloud และแสดงบน Dashboard |

- ตัวเลขห้ามมีเครื่องหมายคำพูด, ห้ามมี `//` คอมเมนต์ในข้อมูลที่ส่งจริง
- ถ้า Node ไม่ส่ง `level_cm` ให้ตั้ง `NODE_MOUNT_HEIGHT_CM` ใน `config.h` แล้ว Gateway จะคำนวณจาก `distance_cm` ให้
- ใช้ `GatewayReceiverTest` ตรวจได้ว่า JSON ของ Node ตรงข้อตกลงครบทุกช่องหรือไม่

**Gateway ตอบ ACK**:
```json
{"ack":123,"node_id":"N1","dup":0,"st":1,"gate":50}
```
- Node รอ ACK ~300 ms ถ้าไม่ได้ให้ส่งซ้ำ (seq เดิม) สูงสุด 3 ครั้ง
- `st` = สถานะ 0 ปกติ / 1 เฝ้าระวัง / 2 วิกฤต → Node ใช้ปรับรอบ deep sleep ได้ (วิกฤต = ตื่นถี่ขึ้น)
- ESP-NOW ต้องอยู่ **channel เดียวกับเราเตอร์** — ล็อก channel ของเราเตอร์ให้ตรงกับ `ESPNOW_CHANNEL`

ดูตัวอย่างครบใน `NodeSimulator/NodeSimulator.ino`

## NETPIE 2020

| Topic | ทิศทาง | ข้อมูล |
|---|---|---|
| `@shadow/data/update` | ส่ง | สถานะล่าสุด: `state, gate, pump, clog, level, flow, rain, p_hpa, t_c, h_pct, pdr, ...` (มี `timestamp`) |
| `@msg/raw/<node_id>` | ส่ง | JSON ดิบจาก Node + `gw_rssi`, `gw_ts`, `seq_status` |
| `@msg/gw/event` | ส่ง | เปลี่ยนสถานะ, บูต, node_timeout, flow_check_failed, mode |
| `@msg/gw/pdr` | ส่ง | `rx, lost, dup, resets, invalid, pdr(%), rssi` ต่อ Node |
| `@msg/gw/cmd` | รับ | `{"gate":50}` `{"pump":1}` `{"mode":"auto"}` `{"estop":1}` `{"photo":1}` `{"sim_clog":0.9}` |

- เปิด **Feed** ของ Device ใน NETPIE (ต้องตั้ง Schema ให้มีฟิลด์ข้างบน) เพื่อเก็บข้อมูลย้อนหลังและทำกราฟใน Freeboard
- สั่ง gate/pump แล้วระบบจะเข้า **manual** และกลับเป็น auto เองหลัง 10 นาที

## State machine

| สถานะ | เงื่อนไขเข้า | ประตู | ปั๊ม | หน้าปัด |
|---|---|---|---|---|
| NORMAL | ระดับน้ำ < `LEVEL_WATCH_CM − HYST` | 0% | ปิด | เขียว |
| WATCH | ระดับน้ำ ≥ `LEVEL_WATCH_CM` หรือ Node เงียบเกิน 90 วิ (fail-safe) | 50% | ปิด | เหลือง |
| CRITICAL | ระดับน้ำ ≥ `LEVEL_HIGH_CM` **และ** AI เจอขยะ ≥ 70% ติดกัน 2 ภาพ | 100% | เปิด | แดง |

- ออกจาก CRITICAL ได้หลังอยู่ครบ 30 วิ และ (น้ำลดต่ำกว่า `LEVEL_HIGH_CM − HYST` หรือ AI เห็นตะแกรงโล่ง 2 ภาพติด)
- หลังเปิดประตู 10 วิ ถ้า flow < 0.5 L/min ติดกัน 3 แพ็กเก็ต → แจ้งเตือน "ประตูเปิดแล้วน้ำไม่ไหล" พร้อมรูป
- ปั๊มทำงานเกิน 5 นาทีติด → พัก 30 วิ (กันปั๊มไหม้)

## ทดสอบโดยไม่ต้องมี Node (พิมพ์ใน Serial Monitor)

```
fake 5          → ระดับน้ำ 5 cm   (NORMAL)
fake 9          → 9 cm            (WATCH ประตู 50%)
clog 0.9        → ให้ AI จำลองตอบว่าขยะ 90%
fake 13         → 13 cm + รออีก 5 วิ ให้ AI รัน 2 รอบ → CRITICAL ประตู 100% ปั๊มเปิด ส่งรูปเข้า Discord
fake 13 0.1     → flow 0.1 L/min → แจ้งเตือนประตูเปิดแต่น้ำไม่ไหล
clog 0  / fake 5 → คลี่คลาย
gate 50 / pump 1 / auto / estop / photo / stats
```
ถ้าไม่พิมพ์ `fake` ใหม่ภายใน 90 วิ ระบบจะถือว่า Node หาย → เข้า WATCH (fail-safe) และแจ้งเตือน ซึ่งเป็นพฤติกรรมที่ตั้งใจไว้

## แผนทดสอบเพื่อเก็บค่าเชิงปริมาณ

| ทดสอบ | วิธี | ดูผลที่ |
|---|---|---|
| PDR | เปิด NodeSimulator ส่งทุก 5 วิ 1 ชม. ที่ระยะ 2 / 10 / 20 m | `@msg/gw/pdr` หรือคำสั่ง `stats` |
| Store-and-Forward | ปิดเราเตอร์ 10 นาที แล้วเปิด → ข้อมูลช่วงนั้นต้องขึ้น Feed ครบและเวลาถูก | Serial `[SNF]` + กราฟ NETPIE |
| Watchdog | ใส่ `while(1);` ชั่วคราวใน task ใด task หนึ่ง → ต้องรีบูตใน 30 วิ และแจ้ง Discord | Serial `reset: task_wdt` |
| ไฟดับตอนวิกฤต | เข้า CRITICAL แล้วถอดปลั๊ก → เสียบใหม่ ประตูต้องเปิด 100% ทันที | หน้าปัดชี้แดงทันทีหลังบูต |
| Latency | เวลาตั้งแต่ Node ส่ง → ประตูขยับ | เทียบ `gw_ts` กับเวลาส่งของ Node |

## ข้อจำกัดที่ควรรู้

- HTTPS ไป Discord/LINE ใช้ `setInsecure()` (ไม่ตรวจใบรับรอง) — พอสำหรับโปรโตไทป์
- LINE Notify ปิดบริการแล้ว โค้ดใช้ **LINE Messaging API** (โควตาฟรีจำกัด จึงส่ง LINE เฉพาะเหตุวิกฤต/ผิดปกติ)
- Store-and-Forward เต็มที่ 512 KB แล้วจะทิ้งข้อมูลใหม่ (นับไว้ใน `snf_dropped`)
- ESP-NOW อาจหลุดช่วงที่ WiFi กำลัง reconnect — ACK + retry ของ Node ช่วยลดผล
- ระหว่างคอมไพล์จะมี warning `legacy MCPWM driver is deprecated` จากไลบรารี ESP32Servo — ไม่เป็นปัญหา

## Node สั่งรีเลย์วาล์วเอง (VALVE_AT_NODE = 1)
Node → Gateway (ทุกครั้งที่ตื่น):
{"node_id":"N1","seq":42,"mode":"active","rain":true,"rain_raw":1850,"water_high":true,
 "valve":false,"distance_cm":12.4,"flow_lpm":3.20,"total_liters":18.75,"ack":6}
  - valve = สถานะวาล์วจริงตอนนี้, ack = cmd_id ล่าสุดที่ Node ทำแล้ว

Gateway → Node (ตอบกลับทันทีหลังได้แพ็กเก็ต, Node ต้องรอรับสักครู่ก่อนหลับ):
{"ack":42,"node_id":"N1","dup":0,"st":1,"gate":50,"cmd_id":7,"valve_open_s":10}
  - มี cmd_id/valve_open_s เฉพาะตอนมีคำสั่ง; valve_open_s = 0 แปลว่าสั่งปิด (manual)
  - ถ้า Node รับได้แค่ {"cmd_id":7,"valve_open_s":10} ให้ตั้ง REPLY_CMD_ONLY 1
  - Gateway ส่งคำสั่งเดิมซ้ำทุกแพ็กเก็ตจนกว่า Node จะส่ง "ack":7 กลับมา
  - cmd_id เก็บใน flash ของ Gateway รีบูตแล้วไม่วนกลับไปเลขเก่า

## หน้าเว็บ/Dashboard สั่งวาล์ว → Gateway → Node
หน้าเว็บ publish ไปที่ @msg/gw/cmd :
  {"valve":1} หรือ {"valve":true}   เปิด VALVE_OPEN_S วินาที
  {"valve":0} หรือ {"valve":false}  ปิด (ส่ง valve_open_s = 0 ให้ Node)
  {"valve_open_s":20}               เปิด 20 วินาที
  {"mode":"auto"}                   กลับให้ Gateway ตัดสินใจเอง (manual กลับ auto เองหลัง 10 นาที)
Gateway ออก cmd_id ใหม่ทันที แล้วส่งให้ Node ตอน Node ตื่นรอบถัดไป
หน้าเว็บ subscribe @msg/gw/event เพื่อรู้ผล:
  {"type":"valve_cmd","detail":"cmd_id=8 open_s=10"}   รับคำสั่งแล้ว รอ Node
  {"type":"valve_done","cmd_id":8,"valve":1}            Node ทำแล้ว
และ @msg/gw/status มี valve, cmd_id, cmd_wait, mode
