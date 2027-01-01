/*
 * BYD HUD ESP32 —— 蓝牙接收 + 屏幕显示
 *
 * 链路：车机 App --蓝牙--> ESP32 --16 字节定长帧 + CRC16--> 解析车速/挡位/电量/续航 -> 屏幕
 *       （帧格式见 protocol.h / docs/PROTOCOL.md）
 *
 * 蓝牙二选一，在 config.h 的 BT_TRANSPORT 里切换（默认 BLE）：
 *   - BT_TRANSPORT_BLE     : 低功耗蓝牙，Nordic UART 服务（设备名 BYD-HUD-BLE）
 *                            初代 ESP32 / S3 / C3 / C6 都能用，App 侧对接见 docs/PROTOCOL_BLE.md
 *   - BT_TRANSPORT_CLASSIC : 经典蓝牙 SPP（设备名 BYD-HUD-SPP），仅初代 ESP32 支持
 *
 * 屏幕二选一，在 config.h 的 HUD_DISPLAY 里切换（默认 ILI9341）：
 *   - HUD_DISPLAY_ILI9341 : 2.4/2.8 寸 SPI TFT 320x240 彩屏
 *   - HUD_DISPLAY_SSD1306 : 0.96 寸 I2C OLED 128x64 单色
 *
 * 行为要点（与车机端 App 约定一致）：
 *   - flags.bit0 == 0 表示数据无效（ADB 掉线 / 信号过期），立即显示 "--"；
 *   - 超过 FRAME_TIMEOUT_MS(300ms) 没收到有效帧，同样显示 "--"，不保留旧车速；
 *   - 蓝牙断开后自动清屏并等待重连，重连后无需重启 ESP32。
 */

#include <Arduino.h>

#include "bt_link.h"
#include "config.h"
#include "hud_ui.h"
#include "protocol.h"

BtLink bt;
FrameParser parser;
HudUi ui;

static HudState state;
static bool linkUp = false;
static bool haveValid = false;
static uint32_t lastValidMs = 0;

static uint32_t framesOk = 0;     // 校验通过的总帧数（含无效帧）
static uint32_t framesInvalid = 0; // 其中 flags.valid==0 的帧
static uint32_t seqGaps = 0;      // 序号不连续次数
static uint16_t lastSeq = 0;
static bool haveSeq = false;

static uint16_t validInWindow = 0;  // 1 秒窗口内有效帧计数
static uint8_t hz = 0;
static uint32_t lastHzMs = 0;
static uint32_t lastUiMs = 0;
static uint32_t lastLogMs = 0;

// ---------------------------------------------------------------------------
// 演示驾驶模式（串口发 "demo" 启动、"stop" 中止，无需手机/车机）
// 模拟工况（单圈约 27.5 秒，共 3 圈 ≈ 83 秒，之后回到 "--" 等待状态）：
//   0 -> 100（6s 快速踩到） -> 保持 -> 120 -> 保持 -> 144 -> 150（>144 变红）
//   -> 保持红色 -> 减速回 0 -> 停车挂 P
// 数据以 20Hz 直接灌入与蓝牙帧相同的显示管线（右上角会显示 ~20Hz）。
// ---------------------------------------------------------------------------
struct DemoSegment { float dur; float target; uint8_t gear; };
static const DemoSegment DEMO_SEGS[] = {
    {6.0f, 100.0f, 3},  // D:  0 -> 100
    {1.5f, 100.0f, 3},  // D:  保持 100
    {2.5f, 120.0f, 3},  // D: 100 -> 120
    {1.5f, 120.0f, 3},  // D:  保持 120
    {2.5f, 144.0f, 3},  // D: 120 -> 144
    {1.0f, 150.0f, 3},  // D: 144 -> 150（超过 144，变红）
    {2.0f, 150.0f, 3},  // D:  保持 150（红色）
    {8.0f,   0.0f, 3},  // D: 150 -> 0 减速
    {3.0f,   0.0f, 0},  // P:  停车
};
static const uint8_t DEMO_LOOPS = 3;

static bool     demoActive = false;
static uint32_t demoT0 = 0;
static uint32_t demoLastInjectMs = 0;
static uint32_t demoFrames = 0;    // 本次演示实际注入的模拟帧数
static char     serLine[24];
static uint8_t  serLen = 0;

static float demoLoopSeconds() {
  float total = 0;
  for (auto &seg : DEMO_SEGS) total += seg.dur;
  return total;
}

// 按单圈内时间求车速/档位（分段线性，状态无关）
static void demoPose(float loopElapsed, float &spd, uint8_t &gear) {
  float from = 0, acc = 0;
  for (auto &seg : DEMO_SEGS) {
    if (loopElapsed < acc + seg.dur) {
      const float t = (loopElapsed - acc) / seg.dur;
      spd = from + (seg.target - from) * t;
      gear = seg.gear;
      return;
    }
    acc += seg.dur;
    from = seg.target;
  }
  spd = 0;
  gear = 0;
}

static void demoStop(bool finished) {
  demoActive = false;
  haveValid = false;
  state = HudState();
  if (finished) {
    Serial.printf("[DEMO] done: %u loops (%.1fs total), frames injected=%lu\n",
                  (unsigned)DEMO_LOOPS, demoLoopSeconds() * DEMO_LOOPS,
                  (unsigned long)demoFrames);
  } else {
    Serial.println(F("[DEMO] stopped by user"));
  }
  demoFrames = 0;
}

static void demoStart() {
  demoActive = true;
  demoT0 = millis();
  demoFrames = 0;
  state = HudState();
  Serial.printf("[DEMO] start: 0->100->120->144->150->0 x%u, %.1fs/loop, ~%.0fs total, 20Hz\n",
                (unsigned)DEMO_LOOPS, demoLoopSeconds(),
                demoLoopSeconds() * DEMO_LOOPS);
}

static void demoTick(uint32_t now) {
  if (!demoActive) return;
  const float total = demoLoopSeconds() * DEMO_LOOPS;
  const float e = (now - demoT0) / 1000.0f;
  if (e >= total) {
    demoStop(true);
    return;
  }
  if (now - demoLastInjectMs < UI_MIN_INTERVAL_MS) return;  // 按手机 20Hz 的节奏注入
  demoLastInjectMs = now;
  demoFrames++;
  float spd;
  uint8_t gear;
  demoPose(fmodf(e, demoLoopSeconds()), spd, gear);
  state.valid = true;
  state.fromTest = true;
  state.speedKmh = spd;
  state.gear = gear;
  state.soc = 68;
  state.rangeKm = 312;
  haveValid = true;
  lastValidMs = now;   // 让 300ms 超时判定在演示期间不生效
  validInWindow++;     // 右上角帧率会显示 ~20Hz，与手机 20Hz 发送时的表现一致
}

static void handleSerialCommand(const char *cmd) {
  if (strcmp(cmd, "demo") == 0) {
    demoStart();
  } else if (strcmp(cmd, "stop") == 0) {
    if (demoActive) demoStop(false);
  }
}

static void pollSerialCommands() {
  while (Serial.available() > 0) {
    const char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      serLine[serLen] = 0;
      if (serLen > 0) handleSerialCommand(serLine);
      serLen = 0;
    } else if (serLen < sizeof(serLine) - 1) {
      serLine[serLen++] = c;
    }
  }
}

static void resetLinkState() {
  parser.reset();
  haveValid = false;
  haveSeq = false;
  state = HudState();
  validInWindow = 0;
  hz = 0;
}

static void handleFrame(const HudFrame &f) {
  framesOk++;
  if (haveSeq && (uint8_t)(f.seq - lastSeq) != 1) {
    seqGaps++;
  }
  lastSeq = f.seq;
  haveSeq = true;

  state.fromTest = f.fromTest();
  state.adbRecovering = f.adbRecovering();

  if (!f.valid()) {
    // 显式无效帧：立即清空显示，不保留上一帧数值
    framesInvalid++;
    haveValid = false;
    state.valid = false;
    return;
  }

  state.speedKmh = f.speedKmh;
  state.gear = f.gear;
  state.soc = f.soc;
  state.rangeKm = f.rangeKm;
  state.valid = true;
  haveValid = true;
  lastValidMs = millis();
  validInWindow++;
}

static void logStatus() {
  if (state.valid) {
    const char g = state.gear <= 3 ? "PRND"[state.gear] : '?';
    Serial.printf("[HUD] link=%d ok=%lu inv=%lu bad=%lu gap=%lu %uHz | %.1f km/h gear=%c soc=%u%% range=%u km%s\n",
                  (int)linkUp, (unsigned long)framesOk, (unsigned long)framesInvalid,
                  (unsigned long)parser.resyncCount(), (unsigned long)seqGaps, (unsigned)hz,
                  state.speedKmh, g, (unsigned)state.soc, (unsigned)state.rangeKm,
                  state.fromTest ? " [TEST]" : "");
  } else {
    Serial.printf("[HUD] link=%d ok=%lu inv=%lu bad=%lu gap=%lu %uHz | no valid data (show --)\n",
                  (int)linkUp, (unsigned long)framesOk, (unsigned long)framesInvalid,
                  (unsigned long)parser.resyncCount(), (unsigned long)seqGaps, (unsigned)hz);
  }
}

void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println();
  Serial.println(F("[BYD-HUD] boot"));

  ui.begin();
#if HUD_DISPLAY == HUD_DISPLAY_SSD1306
  Serial.println(F("[BYD-HUD] display: SSD1306 128x64 OLED (I2C)"));
#else
  Serial.println(F("[BYD-HUD] display: ILI9341 320x240 TFT (SPI)"));
#endif

  if (!bt.begin()) {
    Serial.println(F("[BYD-HUD] ERROR: Bluetooth start failed"));
  } else {
    Serial.printf("[BYD-HUD] Bluetooth %s \"%s\" started, waiting for client...\n",
                  bt.modeName(), bt.deviceName());
  }

  const uint32_t now = millis();
  lastHzMs = lastUiMs = lastLogMs = now;

  Serial.println(F("[BYD-HUD] serial commands: demo (drive 0->100->120->144->150->0 x3) / stop"));
}

void loop() {
  const uint32_t now = millis();

  // ---- 0) 串口命令（demo / stop）----
  pollSerialCommands();

  // ---- 1) 蓝牙连接状态变化 ----
  const bool up = bt.connected();
  if (up != linkUp) {
    linkUp = up;
    if (linkUp) {
      Serial.println(F("[BT] client connected"));
    } else {
      Serial.println(F("[BT] client disconnected"));
      resetLinkState();
    }
  }

  // ---- 2) 读取并解析蓝牙字节流（每次循环最多处理 512 字节，防止饿死界面）----
  // 演示模式运行时跳过蓝牙帧，避免与模拟车况互相覆盖
  int budget = 512;
  while (budget-- > 0 && !demoActive && bt.available() > 0) {
    const int c = bt.read();
    if (c < 0) break;
    parser.push((uint8_t)c);
    HudFrame f;
    while (parser.next(f)) {
      handleFrame(f);
    }
  }

  // ---- 3) 300ms 超时清屏：蓝牙断连 / 对端停发后不得显示旧车速 ----
  // 注意：上面解析帧时 lastValidMs 取的是「当前」millis()，可能比循环开头的 now 大 1~几 ms。
  // 若直接用 (uint32_t)(now - lastValidMs) 会比较出极大值而误判超时，导致画面在数值和 -- 之间乱闪，
  // 所以这里重新取 millis() 并用有符号差比较（差值在几十 ms 内可为负）。
  if (haveValid && (int32_t)(millis() - lastValidMs) > FRAME_TIMEOUT_MS) {
    haveValid = false;
    state.valid = false;
  }

  // ---- 3.5) 演示驾驶模式：20Hz 注入模拟车况（优先于蓝牙数据）----
  demoTick(millis());

  // ---- 4) 统计有效帧率（1 秒窗口）----
  if ((uint32_t)(now - lastHzMs) >= 1000) {
    hz = (uint8_t)(validInWindow > 255 ? 255 : validInWindow);
    validInWindow = 0;
    lastHzMs = now;
  }

  // ---- 5) 刷新屏幕（限帧，未变化的区域不会重绘）----
  if ((uint32_t)(now - lastUiMs) >= UI_MIN_INTERVAL_MS) {
    lastUiMs = now;
    ui.update(state, linkUp, hz);
  }

  // ---- 6) 串口日志 ----
  if ((uint32_t)(now - lastLogMs) >= LOG_INTERVAL_MS) {
    lastLogMs = now;
    logStatus();
  }
}
