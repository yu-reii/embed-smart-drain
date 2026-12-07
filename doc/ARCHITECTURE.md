# System Architecture

Smart Drainage Monitor แบบ Distributed Node–Gateway (ตรงกับหัวข้อ 3 ของรายงาน)

## 1. ภาพรวม

```mermaid
flowchart LR
  subgraph Field["Sensor Node (ESP32, deep sleep 5 min)"]
    S1[HC-SR04 ระดับน้ำ]
    S2[YF-S201 การไหล]
    S3[Raindrop AO/DO]
    S4[LDR]
    A1[Drain valve]
    A2[Pump relay]
  end
  GW["Gateway (ESP32)<br/>Wi-Fi + ESP-NOW<br/>คิวคำสั่ง + ACK, auto/manual, servo gate"]
  CAM["ESP32-CAM<br/>TinyML ตรวจขยะ"]
  NP[("NETPIE 2020<br/>MQTT broker")]
  WEB[Web Dashboard]
  LINE[LINE Alert Bot]

  Field <-->|"ESP-NOW ch 6"| GW
  CAM --> GW
  GW <-->|"MQTT (Wi-Fi)"| NP
  NP <-->|"WSS (TLS)"| WEB
  NP -->|"WSS (TLS)"| LINE
```

## 2. เหตุผลการออกแบบ

1. **แยก Node กับ Gateway:** Node อยู่หน้างานใกล้น้ำ ใช้พลังงานต่ำและหลับได้ ส่วน Gateway ต่ออินเทอร์เน็ตและตัดสินใจ
2. **ESP-NOW ไม่ต้องใช้เราเตอร์:** Node ไม่ต้องต่อ Wi-Fi จึงประหยัดแบตและยังคุมระบบได้เมื่ออินเทอร์เน็ตหลุด
3. **กล้องแยกเป็นอุปกรณ์เอง:** ESP32-CAM ใช้ขา GPIO เกือบหมด จึงไม่ใส่เซนเซอร์/รีเลย์เพิ่มบนบอร์ดนั้น
4. **รองรับหลาย Node:** payload มี `node_id` และสถิติลิงก์แยกตาม Node

## 3. พฤติกรรมของ Node

- calm: อ่านค่า 1 ครั้งแล้ว deep sleep 5 นาที ตื่นก่อนเวลาเมื่อ Raindrop DO ทำงาน (EXT0)
- ฝนตก / น้ำสูง / valve หรือ pump เปิด: อยู่ตื่นและส่งทุก 5 วินาที กลับไปหลับหลังสงบ 60 วินาที
- Water-high: ตั้งที่ระยะ ≤ 14 cm (ระดับ 50% ของถัง 28 cm) ล้างที่ ≥ 15.5 cm (hysteresis)
- ส่งซ้ำสูงสุด 3 ครั้ง และเก็บได้ 5 ข้อความใน RTC memory เมื่อ Gateway ไม่ตอบ (store-and-forward)
- หลังส่งทุกครั้งฟังคำสั่ง 300 ms คำสั่งมี `cmd_id` และ Node ตอบกลับเป็น `ack`

ข้อจำกัด: คำสั่งถึง Node หลังข้อความถัดไปเท่านั้น จึงช้า 5–10 วินาทีตอนตื่น และสูงสุด 5 นาทีตอนหลับ

## 4. MQTT topics (NETPIE, prefix `@msg/`)

| Topic | ผู้ส่ง | ฟิลด์หลัก |
| --- | --- | --- |
| `@msg/raw/N1` | Node (ผ่าน Gateway) | seq, mode, rain, water_high, valve, pump (0/1/2), distance_cm, flow_lpm, total_liters, light, ack |
| `@msg/gw/status` | Gateway | state, mode, gate (0–100), valve, pump, cmd_id |
| `@msg/gw/pdr` | Gateway | id, rx, lost, dup, resets, pdr, rssi, age_s |
| `@msg/gw/event` | Gateway | type, cmd_id, valve, pump, detail |
| `@msg/gw/image` | Gateway / ESP32-CAM | ts, state, ai_label, clog, jpg (base64) |
| `@msg/gw/cmd` | Dashboard | valve_open_s, pump_on_s, valve+pump, mode |

ตัวอย่าง payload เต็มอยู่ที่ Appendix A ของรายงาน

## 5. สถานะที่แสดงบน Dashboard

| สถานะ | เงื่อนไข |
| --- | --- |
| Normal | ระดับ < 50% ไม่มีขยะ |
| Trash detected | ระดับ < 50% พบขยะ |
| Rising | ระดับ ≥ 50% ไม่มีขยะ |
| Critical | ระดับ ≥ 50% และพบขยะ (ส่ง LINE) |
| Sensor error | ไม่มี echo (distance = null) |

ระดับน้ำ = (28 − distance) / 28 × 100%
