# ESP32 GOGO

ESP32-S3 的便携式信息终端框架，采用原生 ESP-IDF 与 LVGL 构建。项目提供统一的显示、按键、电源、网络、存储和应用切换能力，并内置天气时钟、JK BMS、相册与 UGOS NAS 监控。

面向 ESP32-S3-WROOM、240 × 320 竖屏 ST7789、GPS 与单按键的组合硬件；不依赖 Arduino Core。

## 内置应用

| 应用 | 用途 | 主要依赖 |
|---|---|---|
| 天气时钟 | 时间、天气、位置与天气指标 | Wi-Fi、SNTP、GPS、HTTP |
| JK BMS 仪表 | 电池、单体、温度与 GPS 信息 | ESP-NimBLE Central、UART GPS |
| UGOS Monitor | CPU、内存、CPU 温度、`eth0` 网速与六个卷占用率 | Wi-Fi、WSS、LVGL |
| 相册 | LittleFS 中的 R565 图片播放 | LittleFS、LVGL |
| 设置 | 屏幕、Wi-Fi、热点、NAS 与设备参数 | NVS、Web 管理 |

NAS 应用与独立采集端 [ESP32-NAS-Monitor](https://github.com/feixingzhou/ESP32-NAS-Monitor) 配合：开发板进入应用后才建立 WSS 数据流；断开后采集端停止采样。

## 框架结构

```text
components/   ESP-IDF 业务与平台组件
  app_core/     应用注册、切换、共享状态与生命周期
  bms_ble/      JK BMS BLE Central 客户端
  display/      ST7789、LVGL 显示服务
  gallery/      LittleFS 相册
  gps/          NMEA GPS 服务
  nas_monitor/  NAS WSS 客户端与数据解析
  network/      Wi-Fi STA/AP、IPv6、SNTP
  storage/      NVS 设置与 LittleFS 挂载
  ui/           LVGL 页面、主题、字体和图形
  web/          配置页面与 HTTP 服务
main/         启动、服务编排、应用注册
data/         LittleFS 预置图片与天气资源
docs/         接线、架构与使用文档
tool/         字体与图片转换工具
```

详见 [架构与扩展说明](docs/architecture.md)。

## 硬件与接线

- ESP32-S3-WROOM
- ST7789：240 × 320 SPI 屏幕
- UART NMEA GPS 模块
- GPIO21 低电平按键，硬件上拉

接线或改线前请切断 ESP32-S3-WROOM、屏幕和 GPS 的电源。请按所用模块的电平与供电规格配置，下列为固件默认 GPIO 映射。

| 外设 | 信号 | ESP32-S3 GPIO |
|---|---|---:|
| LCD | SDA / MOSI | GPIO38 |
| LCD | SCL / CLK | GPIO39 |
| LCD | CS | GPIO45 |
| LCD | DC | GPIO19 |
| LCD | BL | GPIO20 |
| GPS | TXD → MCU RX | GPIO40 |
| GPS | RXD ← MCU TX | GPIO48 |
| GPS | ON/OFF | GPIO41 |
| 按键 | 低电平唤醒输入 | GPIO21 |

GPS 与屏幕须按各自规格供电并与 ESP32-S3-WROOM 共地。GPIO19/20 被 LCD DC/背光占用，不能同时用于 ESP32-S3 原生 USB。

## 构建与烧录

需要 ESP-IDF 6.0.2。首次构建会由组件管理器获取 LVGL、LittleFS 和 cJSON。

```powershell
C:\Espressif\frameworks\esp-idf-v6.0.2\export.bat
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

默认分区表面向 8MB Flash。`flash` 会同时写入由 `data/` 生成的 LittleFS 镜像。日常仅改 C/C++ 代码时可用 `idf.py -p COMx app-flash`；修改图片、字体或分区表后请完整 `flash`。

热点名为 `ESP-GOGO-XXXXXX`，后缀为设备 SoftAP MAC 的后六位；热点密码为 `12345678`。Web 管理初始密码为 `admin8888`。

## 操作

- 时钟主页：短按打开或切换启动器，长按进入选中应用，双击收起启动器。
- 仪表应用：短按切换综合仪表、BMS、电芯和 GPS，双击返回主页。
- 设置应用：短按选择/修改，长按进入或退出编辑；双击可保存并退出。
- 相册应用：短按下一张，长按重新扫描图片，双击返回主页。
- 超长按进入深度休眠；自动休眠默认 300 秒。

## 配置与安全

Wi-Fi、NAS、显示和其他用户设置保存在每块设备自己的 NVS 分区，因此多块板互不共享配置。普通刷写应用不会清除它们；`erase_flash` 或擦除 NVS 分区会恢复默认配置。当前 NVS 未启用加密，请不要提交真实账号密码。

更多细节见 [快速参考](docs/quick-reference.md)、[迁移状态](docs/migration-status.md) 与 [MIT License](LICENSE)。

## 开发计划

- 继续解耦显示、网络和 App 接口，便于增加独立应用。
- 提供 8MB / 16MB Flash 的独立构建配置，16MB 仅扩展图片存储空间。
- 完成 JK BMS、GPS、Wi-Fi/BLE 共存、相册与深度休眠的稳定性和功耗验证。
- 增加 NAS 告警、历史趋势与可配置磁盘布局。
- 摄像头功能将在硬件型号和无冲突接线确定后，以独立组件重新引入。
