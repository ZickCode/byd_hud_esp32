#include "protocol.h"

#include <string.h>

uint16_t crc16CcittFalse(const uint8_t *data, uint16_t len) {
  uint16_t crc = 0xFFFF;
  for (uint16_t i = 0; i < len; i++) {
    crc ^= (uint16_t)data[i] << 8;
    for (uint8_t b = 0; b < 8; b++) {
      crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

void FrameParser::reset() {
  len_ = 0;
}

void FrameParser::drop(uint8_t n) {
  if (n >= len_) {
    len_ = 0;
    return;
  }
  memmove(buf_, buf_ + n, (size_t)(len_ - n));
  len_ = (uint8_t)(len_ - n);
}

void FrameParser::push(uint8_t byte) {
  if (len_ >= kBufSize) {
    drop(1);  // 理论上不会满，保险起见丢最旧字节
  }
  buf_[len_++] = byte;
}

bool FrameParser::next(HudFrame &out) {
  while (len_ >= 2) {
    // 1) 找帧头 AA 55
    if (buf_[0] != 0xAA || buf_[1] != 0x55) {
      drop(1);
      continue;
    }
    // 2) 帧头对齐但长度不够：等后续字节
    if (len_ < SPP_FRAME_LEN) {
      return false;
    }
    // 3) 长度够了：校验帧尾 + CRC
    const uint16_t crcRecv = (uint16_t)buf_[12] | ((uint16_t)buf_[13] << 8);
    const bool ok = buf_[14] == 0x55 && buf_[15] == 0xAA &&
                    crc16CcittFalse(buf_, 12) == crcRecv;
    if (!ok) {
      // 可能是伪帧头（数据里恰好出现 AA 55），滑动 1 字节继续找
      resyncs_++;
      drop(1);
      continue;
    }
    // 4) 解析字段
    out.seq   = buf_[2];
    out.flags = buf_[3];
    out.speedKmh = (float)((uint16_t)buf_[4] | ((uint16_t)buf_[5] << 8)) / 10.0f;
    out.gear  = buf_[6];
    out.soc   = buf_[7];
    out.rangeKm = (uint16_t)buf_[8] | ((uint16_t)buf_[9] << 8);
    drop(SPP_FRAME_LEN);
    return true;
  }
  return false;
}
