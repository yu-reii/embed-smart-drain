#pragma once
#include "app.h"

// สถิติต่อ Node สำหรับคำนวณ Packet Delivery Rate
struct NodeStats {
  char     id[12];
  uint8_t  mac[6];
  bool     seen;
  uint32_t lastSeq;
  uint32_t received;     // แพ็กเก็ตใหม่ที่ได้รับ (ไม่นับซ้ำ)
  uint32_t lost;         // seq ที่กระโดดข้าม
  uint32_t duplicates;   // ได้ seq ซ้ำ/เก่า
  uint32_t resets;       // Node รีบูต (seq เริ่มใหม่)
  uint32_t invalid;      // JSON เสีย/ข้อมูลผิด
  uint32_t lastRxMs;
  int8_t   lastRssi;
  float pdr() const;   // received / (received + lost)
};

enum class SeqResult : uint8_t { NEW, DUPLICATE, RESET, FIRST };

bool        espnowInit();
// แปลง JSON + ตรวจ node_id/ช่วงค่า. คืน false พร้อมเหตุผล
bool        parseNodePacket(const RawPacket& p, NodeReading& out, char* err, size_t errLen);
SeqResult   updateSeqStats(const NodeReading& r, const uint8_t mac[6]);
void        sendAck(const uint8_t mac[6], const NodeReading& r, SeqResult sr);
void        noteInvalid(const char* nodeId);
NodeStats*  nodeStats(const char* id);
size_t      nodeCount();
NodeStats*  nodeAt(size_t i);
uint32_t    rawQueueDrops();
void        setAckStatus(SysState s, uint8_t gatePct);  // Task 2 อัปเดต เพื่อแนบไปกับ ACK

// คำสั่งวาล์ว/ปั๊มที่ส่งให้ Node (ใช้เมื่อ VALVE_AT_NODE = 1)
// valveS / pumpS = จำนวนวินาที (0 = ปิด, -1 = ไม่สั่งอุปกรณ์นั้น)
void     nodeCmdInit();
uint32_t nodeCmdIssue(int16_t valveS, int16_t pumpS);   // ออก cmd_id ใหม่ ส่งไปกับ ACK
bool     nodeCmdPending(uint32_t* id, int16_t* valveS, int16_t* pumpS);
bool     nodeCmdOnAck(int32_t ack);                 // Node ตอบ "ack":cmd_id → ปิดคำสั่ง
uint32_t nodeCmdLastId();
uint32_t nodeCmdDoneId();
