#pragma once
// ============================================================
// BYD HUD ESP32 —— 蓝牙传输层统一接口
//
// 由 config.h 的 BT_TRANSPORT 在编译期选择实现：
//   - BT_TRANSPORT_BLE     : 低功耗蓝牙，Nordic UART 风格 GATT（默认）
//                            初代 ESP32 / ESP32-S3 / C3 / C6 等均可用
//   - BT_TRANSPORT_CLASSIC : 经典蓝牙 SPP（仅初代 ESP32 支持）
//
// 两者都按「字节流」向上提供同样的 available()/read() 接口，
// 帧解析（protocol.cpp）和界面逻辑与传输方式无关。
// ============================================================

#include <Arduino.h>

#include "config.h"

class BtLink {
 public:
  // 启动蓝牙（经典 SPP 服务端或 BLE 外设广播），成功返回 true
  bool begin();

  // 是否有对端已连接（BLE 模式下任一 central 连上即为 true）
  bool connected() const;

  // 待读取字节数 / 读取一个字节（-1 表示暂无数据）
  int available();
  int read();

  // 当前模式名（用于串口日志），如 "BLE (NUS)" / "Classic SPP"
  const char *modeName() const;

  // 广播/配对用的设备名
  const char *deviceName() const;
};
