#pragma once
// ============================================================
// BYD HUD Bridge 经典蓝牙 SPP 帧协议 v1（详见 docs/PROTOCOL.md）
//
// 16 字节定长帧，小端序：
//   [0]    HEAD0 = 0xAA
//   [1]    HEAD1 = 0x55
//   [2]    seq        帧序号 0..255
//   [3]    flags      bit0 数据有效 / bit1 测试通道 / bit2 ADB 恢复中
//   [4..5] speed      u16 LE，单位 0.1 km/h（0..3000）
//   [6]    gear       0=P 1=R 2=N 3=D 255=未知
//   [7]    soc        0..100，255=未知
//   [8..9] range      u16 LE，单位 km（0..1500）
//   [10..11] reserved
//   [12..13] crc16    u16 LE，CRC-16/CCITT-FALSE，覆盖字节 0..11
//   [14]   TAIL0 = 0x55
//   [15]   TAIL1 = 0xAA
// ============================================================

#include <stdint.h>

static const uint8_t SPP_FRAME_LEN = 16;

struct HudFrame {
  uint8_t  seq   = 0;
  uint8_t  flags = 0;
  float    speedKmh = 0.0f;
  uint8_t  gear  = 255;   // 0=P 1=R 2=N 3=D，255=未知
  uint8_t  soc   = 255;   // 0..100，255=未知
  uint16_t rangeKm = 0;

  bool valid() const         { return (flags & 0x01) != 0; }
  bool fromTest() const      { return (flags & 0x02) != 0; }
  bool adbRecovering() const { return (flags & 0x04) != 0; }
};

// CRC-16/CCITT-FALSE：poly=0x1021 init=0xFFFF 不反转 无异或
uint16_t crc16CcittFalse(const uint8_t *data, uint16_t len);

// 字节流解析器：处理 SPP 粘包 / 半包，校验失败时滑动 1 字节重新同步
class FrameParser {
 public:
  void reset();
  void push(uint8_t byte);          // 每收到 1 个字节调用
  bool next(HudFrame &out);         // 取出一个完整且校验通过的帧
  uint32_t resyncCount() const { return resyncs_; }

 private:
  void drop(uint8_t n);

  static const uint8_t kBufSize = 40;
  uint8_t  buf_[kBufSize];
  uint8_t  len_ = 0;
  uint32_t resyncs_ = 0;            // 校验失败 / 滑动重同步次数
};
