# Hardware Pinout, Power and Safety

Smart Drainage Monitor (Embedded System 2110356)
ตารางนี้ตรงกับ Appendix B ของรายงาน ช่องที่เขียนว่า **TODO** ให้เจ้าของส่วนนั้นตรวจและเติมตามของจริงก่อน commit

## 1. อุปกรณ์ในระบบ

| อุปกรณ์ | บอร์ด | หน้าที่ |
| --- | --- | --- |
| Sensor Node | ESP32 (Node32s) | อ่านเซนเซอร์ในท่อระบาย, คุม valve และ pump, deep sleep |
| Gateway | ESP32 (บอร์ดธรรมดา ไม่ใช่ ESP32-CAM) | รับ ESP-NOW จาก Node, ต่อ NETPIE ผ่าน Wi-Fi, auto/manual, servo gate |
| Camera | ESP32-CAM (AI-Thinker) แยกอีกตัว | ถ่ายภาพตะแกรง, TinyML ตรวจขยะ (Edge Impulse) |

## 2. Pin map ของ Sensor Node (ESP32)

| อุปกรณ์ | ขาโมดูล | ขา ESP32 | หมายเหตุ |
| --- | --- | --- | --- |
| HC-SR04 | Trig | GPIO 5 | วัดระยะถึงผิวน้ำ timeout ≈ 4 m |
| HC-SR04 | Echo | GPIO 18 | ดู 4. เรื่องระดับแรงดัน |
| YF-S201 | Signal | GPIO 19 | Interrupt ขอบขาขึ้น, ~7.5 pulse/s ต่อ 1 L/min |
| Raindrop | AO | GPIO 34 | ฝนตกเมื่อ AO < 2500 |
| Raindrop | DO | GPIO 33 | ใช้ปลุกจาก deep sleep (EXT0) |
| LDR | Signal | GPIO 35 | เฉลี่ย 8 ตัวอย่าง |
| Drain valve (ผ่านรีเลย์) | IN | GPIO 13 | HIGH = เปิด, ถูกดึงเป็น LOW ระหว่าง deep sleep |
| Pump relay | IN | GPIO 16 | HIGH = เปิด, ถูกดึงเป็น LOW ระหว่าง deep sleep |

## 3. Gateway และ ESP32-CAM

| รายการ | ค่า |
| --- | --- |
| Servo gate (รุ่น / ขา / แหล่งไฟ) | TODO (เจ้าของส่วน Gateway) |
| BME280 (ถ้าใช้) และขา I2C | TODO |
| การเชื่อม ESP32-CAM กับ Gateway (Wi-Fi/MQTT หรือสายตรง) | TODO |
| ขาของ ESP32-CAM ที่ใช้ นอกจากกล้อง | TODO |

หมายเหตุสำหรับคนเติม: บน ESP32-CAM ขา IO0, IO2, IO12, IO15 เป็น strapping pin ถ้าต่ออุปกรณ์ที่ดึงระดับไว้ตอนบูต บอร์ดอาจบูตไม่ขึ้น และ IO12–IO15 ใช้ร่วมกับ SD card

## 4. ระดับแรงดันสัญญาณ (ตรวจก่อนสาธิต)

- Echo ของ HC-SR04 ออก 5V แต่ GPIO ของ ESP32 รับได้ 3.3V ควรใช้ตัวต้านทานแบ่งแรงดัน (เช่น 1 kΩ + 2 kΩ) หรือ level shifter
- สัญญาณ YF-S201 ถ้าเซนเซอร์ใช้ไฟ 5V ควรแบ่งแรงดันเช่นเดียวกัน
- สถานะปัจจุบัน: TODO (เจ้าของส่วน Node ยืนยันว่าทำแล้วหรือยัง)

## 5. แหล่งจ่ายไฟ

| ส่วน | แหล่งจ่าย | หมายเหตุ |
| --- | --- | --- |
| ESP32 Node | 5V (USB / power bank) | TODO: ยืนยันแหล่งจ่ายจริง |
| ESP32 Gateway | 5V Micro-USB | |
| ESP32-CAM | 5V ผ่านฐาน ESP32-CAM-MB | ต้องจ่ายกระแสพอ (แนะนำ 2A) |
| Pump / valve | 12V DC 2–3A แยกหม้อแปลง | สวิตช์ผ่านรีเลย์ optocoupler |

กฎการต่อกราวด์: ฝั่งลอจิก (ESP32) ใช้กราวด์ร่วมกันตามที่ออกแบบ ส่วนโหลด 12V ถูกแยกด้วยหน้าสัมผัสรีเลย์ (COM/NO) และไม่ต่อ GND 12V เข้ากับ GND ของ ESP32 ถ้าจะอ้างว่าแยกไฟ (isolation) ฝั่งคอยล์รีเลย์ ให้ถอดจัมเปอร์ `JD-VCC`–`VCC` แล้วจ่าย 5V แยก มิฉะนั้นให้เขียนตามจริงว่า "แยกโหลด 12V ด้วยรีเลย์"

## 6. ความปลอดภัย

- มีสวิตช์ตัดไฟฉุกเฉิน (Emergency Cut-off) ที่ฝั่ง 12V
- ปั๊มและวาล์ววางแยกจากกล่องควบคุมที่ต้องแห้ง (Dry Control Box)
- ปั๊มมี no-flow guard: ถ้าพัลส์การไหล < 5 ใน 5 วินาที จะหยุดปั๊มอัตโนมัติ
- Valve เปิดได้เมื่อระดับน้ำสูงเท่านั้น (สูงสุด 60 วินาที) ปั๊มทำงานได้สูงสุด 120 วินาที
- ระหว่าง deep sleep ขา valve และ pump ถูกดึงเป็น LOW เพื่อให้ปิดเสมอ
