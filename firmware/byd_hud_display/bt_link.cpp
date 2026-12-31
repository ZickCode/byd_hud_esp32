// 蓝牙传输层实现：按 config.h 的 BT_TRANSPORT 编译期二选一
#include "bt_link.h"

#if BT_TRANSPORT == BT_TRANSPORT_BLE

#include <BLE.h>

namespace {
// Nordic UART Service (NUS)：通用 BLE 串口协议，nRF Connect / Serial Bluetooth Terminal
// 以及自定义 App 都按这套 UUID 对接（详见 docs/PROTOCOL_BLE.md）
BLEStream bleSerial(512);
}  // namespace

bool BtLink::begin() {
  BTStatus st = bleSerial.begin(BLE_DEVICE_NAME);
  if (!st) {
    Serial.printf("[BYD-HUD] ERROR: BLEStream begin failed (%s)\n", st.toString());
    return false;
  }
  return true;
}

bool BtLink::connected() const { return bleSerial.isConnected(); }

int BtLink::available() { return bleSerial.available(); }

int BtLink::read() { return bleSerial.read(); }

const char *BtLink::modeName() const { return "BLE (NUS)"; }

const char *BtLink::deviceName() const { return BLE_DEVICE_NAME; }

#elif BT_TRANSPORT == BT_TRANSPORT_CLASSIC

#include <BluetoothSerial.h>

namespace {
BluetoothSerial SerialBT;
}  // namespace

bool BtLink::begin() {
  // 配对设置（esp32 core 4.x 默认两项都不开，不设的话对端发起配对会被直接拒绝）：
  //   enableSSP()  -> 支持 Secure Simple Pairing「Just Works」，手机/车机弹框点配对即可，无需输入 PIN
  //   setPin("1234") -> 兼容只支持传统 PIN 配对的设备（如老车机）
  SerialBT.enableSSP();
  SerialBT.setPin("1234");

  if (!SerialBT.begin(BT_DEVICE_NAME)) {
    Serial.println(F("[BYD-HUD] ERROR: BluetoothSerial.begin failed"));
    return false;
  }
  return true;
}

bool BtLink::connected() const { return SerialBT.hasClient(); }

int BtLink::available() { return SerialBT.available(); }

int BtLink::read() { return SerialBT.read(); }

const char *BtLink::modeName() const { return "Classic SPP"; }

const char *BtLink::deviceName() const { return BT_DEVICE_NAME; }

#else
#error "BT_TRANSPORT 必须是 BT_TRANSPORT_BLE 或 BT_TRANSPORT_CLASSIC"
#endif
