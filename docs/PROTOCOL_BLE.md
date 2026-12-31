# BLE 传输规范（Nordic UART 风格 GATT）

本文件描述 ESP32 HUD 固件在 **BLE 模式**（`config.h` 中 `BT_TRANSPORT == BT_TRANSPORT_BLE`，当前默认）下的 GATT
接口，供车机 App（Android）侧对接使用。载荷帧格式（16 字节 + CRC16）与 [`PROTOCOL.md`](PROTOCOL.md) 完全相同，
BLE 只替换“怎么把字节送到 ESP32”。

## 1. 角色与广播

| 项目 | 值 |
|---|---|
| ESP32 角色 | BLE 外设 / GATT 服务端（Peripheral） |
| 车机 App 角色 | BLE 中心设备 / GATT 客户端（Central） |
| 广播设备名 | `BYD-HUD-BLE`（`config.h` 的 `BLE_DEVICE_NAME`，<= 29 字节） |
| 广播类型 | 传统广播（Legacy Advertising），广播包内含 NUS 服务 UUID |
| 配对 / 绑定 | **不需要**。所有特征权限为开放读写（无加密、无 PIN、不弹配对框） |
| 断线重连 | 断开后 ESP32 自动重新广播，App 重新扫描/重连即可，无需重启 ESP32 |

扫描过滤建议：**按服务 UUID `6e400001-b5a3-f393-e0a9-e50e24dcca9e` 过滤**（广播包里带），再核对设备名
`BYD-HUD-BLE`。只按设备名过滤也行，但部分车机扫描结果里 `device.name` 可能为空（需要主动连接或在
scan result 中取，Android 上使用 `ScanFilter` + `ScanResult` 即可）。不要按 MAC 过滤，ESP32 的 BLE 地址每次可能不同。

## 2. GATT 表（Nordic UART Service，NUS）

| 项 | UUID | 属性 | 方向 | 说明 |
|---|---|---|---|---|
| Service | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` | 主服务 | — | Nordic UART Service |
| RX 特征 | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` | Write / Write Without Response | App → ESP32 | **数据写入特征**，App 把 16 字节帧写到这里 |
| TX 特征 | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` | Read / Notify | ESP32 → App | 保留（当前固件不主动发数据）；订阅与否都不影响收帧 |

ESP32 侧由 Arduino-ESP32 core 4.0 的 `BLEStream`（`libraries/BLE`）实现，与 nRF Connect、Serial Bluetooth
Terminal、Nordic UART 等通用 BLE 串口工具兼容，可直接先用 nRF Connect 验证链路。

## 3. 数据格式与写入方式

- 报文格式：**完全沿用 [`PROTOCOL.md`](PROTOCOL.md) 的 16 字节定长帧**（`AA 55 ...` 帧头 + 序号 + 标志 + 车速/挡位/电量/续航 + CRC16-CCITT-FALSE）。
- 帧就是普通字节流：ESP32 按字节流解析（滑动窗口重同步），所以一次写 16 字节整帧、拆成多次写、或把多帧拼在一次写里都能解析。
- **推荐做法：一次 GATT 写恰好一帧（16 字节），10 Hz 发送。**
  - BLE 默认 ATT MTU 23，单次写有效载荷 20 字节，16 字节刚好一包，不需要分片；
  - 不需要调用 `requestMtu`；如果 App 主动请求了更大 MTU 也没问题。
- 写入类型：优先 **Write Without Response（`WRITE_TYPE_NO_RESPONSE`）**，延迟最低；用 Write（带响应）也可以。
  不要发长度不是 16 字节的“半个帧”除非你明确知道下一段会补齐，否则只是浪费一次重同步。
- 发送频率：10 Hz（与 `PROTOCOL.md` 一致）；超过速率的连续写入会合并在 ESP32 接收缓冲里，最终帧率以解析结果为准。
- 无效帧（`flags.bit0=0`）照发，ESP32 会立刻清屏显示 `--`；发不出数据时超过 300 ms 自动清屏，不依赖额外心跳。

## 4. Android 对接参考（Kotlin，精简版）

仅示意关键流程，实际合入 `BYD-HUD-Bridge` 时按你的 MVVM/协程结构封装即可。

```kotlin
object HudBle {
    val SERVICE: UUID = UUID.fromString("6e400001-b5a3-f393-e0a9-e50e24dcca9e")
    val RX_CHAR: UUID = UUID.fromString("6e400002-b5a3-f393-e0a9-e50e24dcca9e")
    const val DEVICE_NAME = "BYD-HUD-BLE"
}

// 1) 扫描（Android 12+ 需 BLUETOOTH_SCAN / BLUETOOTH_CONNECT 运行时权限；
//    Android 11 及以下扫描 BLE 需定位权限且打开系统定位开关）
val filter = ScanFilter.Builder()
    .setServiceUuid(ParcelUuid(HudBle.SERVICE))
    .build()
val settings = ScanSettings.Builder()
    .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
    .build()
leScanner.startScan(listOf(filter), settings, scanCallback)

// 2) 扫描回调里连接（过滤名字做二次确认）
override fun onScanResult(callbackType: Int, result: ScanResult) {
    if (result.device.name == HudBle.DEVICE_NAME && !connecting) {
        connecting = true
        leScanner.stopScan(scanCallback)
        gatt = result.device.connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
    }
}

// 3) GATT 回调：连上后直接发现服务（不需要 MTU 协商、不需要配对、不需要写 CCCD）
private val gattCallback = object : BluetoothGattCallback() {
    override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
        if (newState == BluetoothProfile.STATE_CONNECTED) {
            g.discoverServices()
        } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
            // 清空状态，延迟 1~2s 后重新扫描；ESP32 侧会自动重新广播
        }
    }

    override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
        val rx = g.getService(HudBle.SERVICE)?.getCharacteristic(HudBle.RX_CHAR) ?: return
        rx.writeType = BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
        gatt = g
        rxChar = rx
    }

    override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) {
        writing = false
        drainWriteQueue()   // 串行发下一帧（见下）
    }
}

// 4) 发送：10Hz 每帧 16 字节，串行化 GATT 写，队列满时丢最旧帧避免积压
private val writeQueue = ArrayDeque<ByteArray>()
private var writing = false

fun sendFrame(frame: ByteArray) {           // frame.size == 16，内容见 docs/PROTOCOL.md
    if (writeQueue.size >= 8) writeQueue.removeFirst()
    writeQueue.addLast(frame)
    drainWriteQueue()
}

private fun drainWriteQueue() {
    val g = gatt ?: return
    val ch = rxChar ?: return
    if (writing) return
    val frame = writeQueue.removeFirstOrNull() ?: return
    writing = true
    ch.value = frame
    g.writeCharacteristic(ch)                // API 33+ 也可用 g.writeCharacteristic(ch, frame, WRITE_TYPE_NO_RESPONSE)
}
```

调试建议：先用手机上的 **nRF Connect** 连 `BYD-HUD-BLE`，找到 RX 特征写一条 16 字节测试帧（可用 `tests/protocol_test.cpp`
里的样例帧），串口应出现 `ok` 计数增长、屏幕数字更新；确认固件链路正常后再调 Android 代码。

## 5. 与经典蓝牙 SPP 模式的切换

`firmware/byd_hud_display/config.h`：

```c
#define BT_TRANSPORT BT_TRANSPORT_BLE      // 默认：BLE，设备名 BYD-HUD-BLE（nRF Connect 等通用工具可直连）
// 切回经典蓝牙 SPP：#define BT_TRANSPORT BT_TRANSPORT_CLASSIC   // 设备名 BYD-HUD-SPP
```

改完重新 `./scripts/build.sh` / `./scripts/flash.sh` 即可。两种模式共用同一份帧解析与界面代码，串口日志格式一致
（BLE 模式启动行是 `Bluetooth BLE (NUS) "BYD-HUD-BLE" started...`）。

## 6. 排障

| 现象 | 排查 |
|---|---|
| 车机扫不到 `BYD-HUD-BLE` | 确认固件是 BLE 模式（串口启动日志 `Bluetooth BLE (NUS)`）；确认用的是 BLE 扫描而非经典蓝牙扫描；Android 12+ 检查 `BLUETOOTH_SCAN` 权限、Android 11 及以下检查定位权限与定位开关；距离拉开重试 |
| 扫描到连上但 `discoverServices` 找不到 NUS 服务 | App 里 UUID 大小写无所谓，但 128 位 UUID 必须完整匹配；确认连的是 `BYD-HUD-BLE` 而不是同名旧设备 |
| 连上后串口 `link=1` 但 `ok` 不增 | App 写到了 TX 特征（只读/Notify，写不进去）；确认写入的是 RX 特征 `6e400002-...`；抓包看 GATT 写是否成功 |
| 屏幕一直 `--` 但 `ok` 在涨 | 帧内容 `flags.bit0=0` 或字段越界（看 `inv` 计数）；协议载荷见 `docs/PROTOCOL.md` |
| 车速更新慢/跳变 | App 写入未串行化（BLE 同时只允许一个 GATT 操作）；按上面示例用队列 + 回调串行发送 |
| 断线后长时间不重连 | ESP32 断开后会自动重新广播；App 侧需要重新 `startScan`，不能只靠旧 `BluetoothGatt` 自动回连 |
