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
}

void loop() {
  const uint32_t now = millis();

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
  int budget = 512;
  while (budget-- > 0 && bt.available() > 0) {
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
