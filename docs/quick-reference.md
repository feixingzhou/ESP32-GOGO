# 开发速查

## 模块映射

| 功能 | 原生实现 | 目录 |
|---|---|---|
| 板型与引脚 | Kconfig 板型选项、`board_config.h` | `components/board` |
| 显示 | `esp_lcd`、ST7789、LVGL | `components/display`、`components/ui` |
| BLE | ESP-NimBLE Central/Observer | `components/bms_ble` |
| BMS 历史 | 24 字节 Flash 循环记录（16MB 为 6 MiB、8MB 为 2 MiB）、InfluxDB v2 写入 | `components/bms_history` |
| Wi-Fi | `esp_wifi` STA/AP/APSTA、Modem-sleep | `components/network` |
| Web | `esp_http_server` | `components/web` |
| 设置/文件 | NVS、LittleFS | `components/storage` |
| GPS | UART1 事件队列、NMEA GGA/RMC | `components/gps` |
| 相机 | OV5640、esp32-camera（仅一代板型） | `components/camera` |

## 常用命令

```powershell
& "<ESP-IDF-6.0.2>\export.ps1"

# 二代 16MB（默认，无相机）
cmake --preset esp32s3-gogo2-16m
cmake --build --preset esp32s3-gogo2-16m-build
idf.py -B build-gogo2-16m -p COMx flash monitor

# 一代 16MB（含相机）
cmake --preset esp32s3-gogo-16m
cmake --build --preset esp32s3-gogo-16m-build
idf.py -B build-gogo-16m -p COMx flash monitor

# 一代 8MB 兼容
cmake --preset esp32s3-gogo-8m
cmake --build --preset esp32s3-gogo-8m-build
idf.py -B build-gogo-8m -p COMx flash monitor

idf.py -B build-gogo2-16m menuconfig
idf.py -B build-gogo2-16m size
```

机型由 `components/board/Kconfig` 的 `BOARD_VARIANT` 决定，默认值来自 `sdkconfig.board-gogo.defaults`（一代）或 `sdkconfig.board-gogo2.defaults`（二代），各 preset 通过 `SDKCONFIG_DEFAULTS` 叠加。板级引脚统一维护在 `components/board/include/board_config.h`：

| 信号 | 一代（`BOARD_VARIANT_GOGO`） | 二代（`BOARD_VARIANT_GOGO2`） |
|---|---|---|
| LCD MOSI / SCLK / CS / DC / BL | 38 / 39 / 45 / 19 / 20 | 7 / 15 / 5 / 6 / 4 |
| 按键（EXT0 低电平唤醒） | GPIO21 | GPIO14 |
| GPS RX / TX / ON-OFF | 40 / 48 / 41 | 1 / 2 / 42 |
| 相机 | OV5640，GPIO3 电源、GPIO4/5 SCCB、GPIO6/7/13/15 同步、GPIO8–18 数据 | 无相机组件 |

字体和图片工具依赖 Pillow：`python -m pip install Pillow`。中文字体重新生成还需要 Node.js，并先执行 `npm install --prefix tool/font --no-save lv_font_conv`。

```powershell
python tool/font/gen_lvgl_font.py
python tool/font/gen_lvgl_numeric_fonts.py
python tool/font/check_ui_glyphs.py
python tool/image/convert_image_to_r565.py input.png data/images/output.r565
```

## 分区

16MB 预设使用 `partitions_16m.csv`：

| 分区 | 大小 | 用途 |
|---|---:|---|
| NVS | 24 KiB | 设置和天气缓存 |
| factory | 4 MiB | 应用 |
| bmslog | 6 MiB | JK BMS 历史循环记录 |
| LittleFS | 5.875 MiB | 图片和天气素材（起始 0xA10000） |
| coredump | 64 KiB | 崩溃转储 |

8MB 预设（仅一代兼容）使用 `partitions.csv`：factory 2.5 MiB、bmslog 2 MiB、LittleFS 3.375 MiB。

## Web

- `GET /`：状态、空间、上传与图片管理页面
- `GET /api/status`：设备状态 JSON
- `GET /api/storage`：LittleFS 空间 JSON
- `GET /api/images`：R565 图片列表 JSON
- `POST /api/image?name=xxx.r565`：上传图片
- `POST /api/image/delete?name=xxx.r565`：删除图片
- `POST /api/image/rename?name=old.r565&to=new.r565`：重命名图片
- `GET /api/wifi/scan`：扫描附近 AP
- `POST /api/settings/wifi?ssid=...&password=...&enabled=1&ap=0`：新增或更新 Wi-Fi（最多 5 组），由主任务异步应用
- `POST /api/settings/wifi?deleteSsid=...`：删除指定的已保存 Wi-Fi

兼容旧管理页的路由仍可使用：`/scan`、`/save`、`/status`、`/space`、`/list`、`/upload`、`/delete`、`/rename`。上传先写入 `.part` 临时文件，限制 R565 尺寸和 LittleFS 剩余空间，校验后以不覆盖已有文件的原子改名提交。
- 上传请求头：`X-Admin-Password`

上传先写入 `.part`，校验 R565 头、尺寸与像素长度后再原子重命名，避免断线或错误文件留下半成品。所有写操作均要求管理密码。

## NVS 兼容键

命名空间：`bmsmon`。

`sleepSec`、`bmsName`、`bright`、`rot180`、`gpsHz`、`wifiPass`、`staSsid0..4`、`staPass0..4`、`wifiCnt`、`wifiLast`、`wifiOn`、`apOn`、`slideSec`、`locValid`、`locLat`、`locLon`、`locDistrict`、天气缓存键、NAS/相机键、`histOn`、`histUrl`、`histOrg`、`histBucket`、`histToken`。

当前 `cfgVer=8`。v4 最多保存 5 组路由器账号；v6 增加 NAS，v7 增加相机，v8 增加 BMS 历史上传配置。旧版设置会逐级保留并自动迁移。断线后优先重连 `wifiLast` 指向的上次成功网络，它不可见时改选 RSSI 最强的已保存网络。

## 休眠与唤醒

进入深度休眠前先确认按键已经释放，再依次保存运行状态并停止 Web、天气、BLE、GPS 和 Wi-Fi，使 ST7789 进入 Sleep-In，最后关闭背光。LCD 背光、GPS ON/OFF 和 LCD SPI 控制线通过 GPIO hold 保持安全电平（引脚按板型由 `board_config.h` 选择）。

按键（一代 GPIO21、二代 RTC GPIO14）使用 EXT0 低电平唤醒，并使能对应的 RTC 上拉。代码最多等待按键释放 2 秒；仍为低电平会在关闭外设前取消休眠，避免设备停留在半关闭状态。启动时解除 hold，并用 RTC 内存记录启动和深睡次数。

### 功耗优化建议

当前 BMS 仪表会关闭 STA，按收到的有效 JK 状态帧写入本地历史；退出后再联网批量补传。BLE 通知回调只入队，JK 拼帧与解析在独立任务进行。Wi-Fi 支持 STA/AP/APSTA、退避重连、IPv4/IPv6 状态、RSSI、SNTP 和 `WIFI_PS_MIN_MODEM`。实机阶段建议测量三组电流：正常显示、熄屏联网、深度休眠。若要求更低的待机功耗，可进一步：

1. 给 LCD 和 GPS 增加可控负载开关，避免模块静态漏电。
2. 不需要 Web/天气时默认关闭 Wi-Fi；需要联网时再开启。
3. 确认板载 LDO、USB-UART 和电源指示灯的静态消耗。
4. 若按键外部上拉已经可靠，可关闭内部上拉后复测。
5. 若需要定时后台采样，再增加 Timer wake；当前只允许按键唤醒。

## BLE 兼容

扫描名称默认前缀为 `JK_BMS`。JK 数据通道为 16 位 `FFE0/FFE1`；连接后发现可写、通知特征和 CCCD，不再依赖 Arduino NimBLE 封装。`f000ffc0/ffc1/ffc2` 是 TI OAD 固件升级服务，不作为 BMS 数据通道使用。
