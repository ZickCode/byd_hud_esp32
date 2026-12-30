// 主机端协议解析单元测试（不依赖 Arduino，可用 clang++/g++ 直接编译）
//   clang++ -std=c++17 -Wall -Wextra -I firmware/byd_hud_display \
//       tests/protocol_test.cpp firmware/byd_hud_display/protocol.cpp -o /tmp/protocol_test && /tmp/protocol_test
#include <cstdio>
#include <cstring>
#include <vector>

#include "protocol.h"

static int g_fail = 0;

#define CHECK(cond)                                                      \
  do {                                                                   \
    if (!(cond)) {                                                       \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);             \
      g_fail++;                                                          \
    }                                                                    \
  } while (0)

static void putU16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFF);
  p[1] = (uint8_t)(v >> 8);
}

static void buildFrame(uint8_t out[16], uint8_t seq, uint8_t flags, float speedKmh,
                       uint8_t gear, uint8_t soc, uint16_t rangeKm) {
  memset(out, 0, 16);
  out[0] = 0xAA;
  out[1] = 0x55;
  out[2] = seq;
  out[3] = flags;
  putU16(out + 4, (uint16_t)(speedKmh * 10.0f + 0.5f));
  out[6] = gear;
  out[7] = soc;
  putU16(out + 8, rangeKm);
  putU16(out + 12, crc16CcittFalse(out, 12));
  out[14] = 0x55;
  out[15] = 0xAA;
}

static std::vector<HudFrame> feedAll(FrameParser &p, const std::vector<uint8_t> &bytes) {
  std::vector<HudFrame> frames;
  for (uint8_t b : bytes) {
    p.push(b);
    HudFrame f;
    while (p.next(f)) frames.push_back(f);
  }
  return frames;
}

int main() {
  // 1) CRC-16/CCITT-FALSE 标准校验值
  {
    const uint8_t *s = (const uint8_t *)"123456789";
    CHECK(crc16CcittFalse(s, 9) == 0x29B1);
  }

  // 2) 逐字节喂入一条完整帧
  {
    FrameParser p;
    uint8_t raw[16];
    buildFrame(raw, 7, 0x03, 88.6f, 3, 78, 420);
    auto frames = feedAll(p, std::vector<uint8_t>(raw, raw + 16));
    CHECK(frames.size() == 1);
    CHECK(frames[0].seq == 7);
    CHECK(frames[0].valid());
    CHECK(frames[0].fromTest());
    CHECK(!frames[0].adbRecovering());
    CHECK(frames[0].speedKmh > 88.59f && frames[0].speedKmh < 88.61f);
    CHECK(frames[0].gear == 3);
    CHECK(frames[0].soc == 78);
    CHECK(frames[0].rangeKm == 420);
    CHECK(p.resyncCount() == 0);
  }

  // 3) 拆包：帧被拆成两段、中间隔几次调用
  {
    FrameParser p;
    uint8_t raw[16];
    buildFrame(raw, 1, 0x01, 0.0f, 0, 100, 500);
    std::vector<uint8_t> bytes(raw, raw + 16);
    std::vector<HudFrame> frames;
    for (size_t i = 0; i < bytes.size(); i++) {
      p.push(bytes[i]);
      HudFrame f;
      bool got = p.next(f);
      if (i < 15) CHECK(!got);
      else CHECK(got && f.seq == 1 && f.gear == 0);
    }
  }

  // 4) 粘包：两条帧背靠背，末尾不追加任何字节也要把第二条吐出来
  {
    FrameParser p;
    uint8_t a[16], b[16];
    buildFrame(a, 0, 0x01, 12.3f, 3, 50, 300);
    buildFrame(b, 1, 0x01, 12.4f, 3, 50, 300);
    std::vector<uint8_t> bytes;
    bytes.insert(bytes.end(), a, a + 16);
    bytes.insert(bytes.end(), b, b + 16);
    auto frames = feedAll(p, bytes);
    CHECK(frames.size() == 2);
    CHECK(frames[0].seq == 0 && frames[1].seq == 1);
  }

  // 5) 无效帧（flags.bit0=0）应能正常解析且 valid()==false
  {
    FrameParser p;
    uint8_t raw[16];
    buildFrame(raw, 9, 0x00, 0.0f, 255, 255, 0);
    auto frames = feedAll(p, std::vector<uint8_t>(raw, raw + 16));
    CHECK(frames.size() == 1);
    CHECK(!frames[0].valid());
    CHECK(frames[0].gear == 255 && frames[0].soc == 255);
  }

  // 6) 前导垃圾含伪帧头 AA 55：必须滑动重同步，最终拿到真正的帧
  {
    FrameParser p;
    uint8_t raw[16];
    buildFrame(raw, 42, 0x01, 66.6f, 3, 88, 512);
    std::vector<uint8_t> bytes = {0x00, 0xFF, 0xAA, 0x55, 0x01, 0x02, 0xAA, 0x55, 0x99};
    bytes.insert(bytes.end(), raw, raw + 16);
    auto frames = feedAll(p, bytes);
    CHECK(frames.size() == 1);
    CHECK(frames[0].seq == 42 && frames[0].rangeKm == 512);
    CHECK(p.resyncCount() > 0);
  }

  // 7) CRC 损坏帧后紧跟正常帧：坏帧丢弃、好帧照收
  {
    FrameParser p;
    uint8_t bad[16], good[16];
    buildFrame(bad, 10, 0x01, 30.0f, 2, 60, 200);
    bad[13] ^= 0x01;  // 破坏 CRC
    buildFrame(good, 11, 0x01, 31.0f, 2, 60, 200);
    std::vector<uint8_t> bytes;
    bytes.insert(bytes.end(), bad, bad + 16);
    bytes.insert(bytes.end(), good, good + 16);
    auto frames = feedAll(p, bytes);
    CHECK(frames.size() == 1);
    CHECK(frames[0].seq == 11);
  }

  // 8) 载荷里恰好出现 AA 55：不应影响真帧解析
  {
    FrameParser p;
    uint8_t raw[16];
    // reserved 字段填成 AA 55（合法帧的载荷）
    buildFrame(raw, 20, 0x01, 55.5f, 3, 70, 350);
    raw[10] = 0xAA;
    raw[11] = 0x55;
    putU16(raw + 12, crc16CcittFalse(raw, 12));
    auto frames = feedAll(p, std::vector<uint8_t>(raw, raw + 16));
    CHECK(frames.size() == 1);
    CHECK(frames[0].seq == 20 && frames[0].speedKmh > 55.49f);
  }

  // 9) reset 后不残留半帧
  {
    FrameParser p;
    uint8_t raw[16];
    buildFrame(raw, 5, 0x01, 10.0f, 3, 10, 100);
    for (int i = 0; i < 8; i++) p.push(raw[i]);
    p.reset();
    auto frames = feedAll(p, std::vector<uint8_t>(raw, raw + 16));
    CHECK(frames.size() == 1 && frames[0].seq == 5);
  }

  // 10) 随机字节流里夹一条有效帧
  {
    FrameParser p;
    uint8_t raw[16];
    buildFrame(raw, 77, 0x01, 120.8f, 3, 44, 333);
    std::vector<uint8_t> bytes = {0xAA, 0x12, 0x55, 0xAA, 0xAA, 0x55, 0x00};
    bytes.insert(bytes.end(), raw, raw + 16);
    bytes.push_back(0xAA);
    auto frames = feedAll(p, bytes);
    CHECK(frames.size() == 1);
    CHECK(frames[0].seq == 77 && frames[0].gear == 3 && frames[0].soc == 44);
  }

  if (g_fail == 0) {
    printf("all protocol tests passed\n");
    return 0;
  }
  printf("%d check(s) failed\n", g_fail);
  return 1;
}
