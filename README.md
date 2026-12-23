# ESP32 GOGO

ESP32-S3 的便携式信息终端框架，采用原生 ESP-IDF 与 LVGL 构建。项目提供统一的显示、按键、电源、网络、存储和应用切换能力，并内置天气时钟、JK BMS、相册与 UGOS NAS 监控。

面向 ESP32-S3-WROOM、240 × 320 竖屏 ST7789、GPS 与单按键的组合硬件；不依赖 Arduino Core。

## 内置应用

| 应用 | 用途 | 主要依赖 |
|---|---|---|
| 天气时钟 | 时间、天气、位置与天气指标 | Wi-Fi、SNTP、HTTP、已保存的位置 |
| JK BMS 仪表 | 电池、单体、温度、GPS 与离线历史记录 | ESP-NimBLE Central、UART GPS、InfluxDB |
| UGOS Monitor | CPU、内存、CPU 温度、`eth0` 网速与六个卷占用率 | Wi-Fi、WSS、LVGL |
| 相册 | LittleFS 中的 R565 图片播放 | LittleFS、LVGL |
| 设置 | 屏幕、Wi-Fi、热点、NAS 与设备参数 | NVS、Web 管理 |
| 相机 | 独立相机预览 | esp32-camera、LVGL |
| 拓竹打印机 | Bambu Cloud 任务进度、盘面缩略图、耗材与告警 | MQTT、HTTPS、LVGL |

NAS 应用与独立采集端 [ESP32-NAS-Monitor](https://github.com/feixingzhou/ESP32-NAS-Monitor) 配合：开发板进入应用后才建立 WSS 数据流；断开后采集端停止采样。NAS 内有三个页面：概览与实时网速、每 3 秒采样的 CPU/内存/温度趋势、以及磁盘容量与剩余空间。进入 NAS 后短按切换页面，双击返回主页。

## 框架结构

```text
components/   ESP-IDF 业务与平台组件
  app_core/     应用描述、切换、共享状态与生命周期基础
  bms_ble/      JK BMS BLE Central 客户端
  bms_history/  16MB 构建为 6 MiB、8MB 构建为 2 MiB 的 BMS 循环记录与 InfluxDB 补传
  display/      ST7789、LVGL 显示服务
  gallery/      LittleFS 相册
  gps/          DX-GP22 生命周期、NMEA 解析、测速与里程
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

## 应用模块注册框架

应用的生命周期由 `main/app_module.h` 中的 `AppModule` 描述，统一包含：

- `page`：把应用映射到当前 `AppPage`。
- `start` / `stop`：进入、离开应用，以及进入深度休眠时的清理。
- `update`：应用自己的周期任务和刷新判断。
- `button`：处理短按、长按和双击。
- `render`：绘制到 LVGL，或声明由应用组件自行占用屏幕。
- `network_policy` / `keeps_gps_active`：声明 STA 运行策略和 GPS 生命周期需求。

所有模块集中注册在 `main/main.cpp` 的 `kAppModules` 中。启动器列表会从该注册表自动生成，应用切换、按键分发、周期更新、页面映射和网络/GPS策略都通过当前模块查找，不需要再向多个 `switch` 添加分支。

新增应用时，通常只需要：

1. 在组件中实现应用功能及上述回调函数。
2. 为应用增加一个 `AppId`。
3. 在 `kAppModules` 增加一项注册，填写名称、回调和运行策略。

```cpp
{{AppId::EXAMPLE, "示例", true}, example_page,
 example_start, example_stop, example_update,
 example_button, example_render,
 AppNetworkPolicy::OFFLINE, false},
```

删除应用时移除对应注册项和组件即可。需要共享网络、GPS或屏幕资源的应用，应在注册项中明确声明策略；相册、相机这类独立绘制应用使用自己的 `render` 回调，普通页面则复用 LVGL 渲染服务。

## 当前资源生命周期

| 场景 | Wi-Fi STA | GPS | 说明 |
|---|---|---|---|
| 天气时钟 | 按需开启 | 关闭 | 启动时及每 30 分钟开启刷新窗口，天气使用 NVS 中保存的最后一次有效位置 |
| 仪表（四个子页面） | 关闭 | 开启 | GPS 在综合仪表、BMS、电芯、GPS 页面之间切换时不会重启 |
| NAS | 持续开启 | 关闭 | 保持 WSS 数据流 |
| 拓竹打印机 | 持续使用 | 关闭 | 退出后停止云端连接 |
| 设置、相册、相机 | 关闭 | 关闭 | 配置热点 AP 是否开启由用户设置单独决定 |
| 屏幕休眠 | 保持当前应用状态 | 保持当前应用状态 | 只关闭显示，不等于整机深度休眠 |
| 深度休眠 | 关闭 | 关闭 | 停止业务模块后进入低功耗状态 |

Wi-Fi 的模式切换、配置写入和连接请求已串行化，重复的 `STA_START`、重连定时器和应用启动请求会合并，避免连接过程中再次执行 `esp_wifi_set_config()`。断线重连采用 1、2、4、8、16、30 秒退避；如果时钟页的 Wi-Fi 会话启动失败，10 秒后重新尝试，而不是等待下一次 30 分钟天气刷新。

GPS 只在进入“仪表”应用时拉高 GPIO41 并启动 UART 任务，退出仪表或进入深度休眠时拉低 GPIO41。GPIO41 是 DX-GP22 的低有效 ON/OFF 输入，不是 VDD 电源开关，固件也不会发送串口休眠或冷启动命令。测速以校验正确的 RMC UTC 时间为基准，不依赖主循环刷新间隔；同时包含无效定位淘汰、重复/倒序样本过滤、突刺限制、起停门限、时间常数平滑和 1.8 秒数据过期。详细原理、热/冷启动判断和室外测试步骤见 [DX-GP22 GPS 行为与验证](docs/gps-dx-gp22.md)。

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

需要 ESP-IDF 6.0.2。首次构建会由组件管理器获取 LVGL、LittleFS 和 cJSON。先进入 ESP-IDF 6.0.2 的 PowerShell 环境；如果没有使用开始菜单中的 ESP-IDF PowerShell，可手动运行安装目录里的 `export.ps1`。

```powershell
& "<ESP-IDF-6.0.2>\export.ps1"

# 16MB：4 MiB APP + 6 MiB BMS 历史 + 5.875 MiB LittleFS
cmake --preset esp32s3-16m
cmake --build --preset esp32s3-16m-build
idf.py -B build-16m -p COMx flash monitor

# 8MB：2.5 MiB APP + 2 MiB BMS 历史 + 3.375 MiB LittleFS
cmake --preset esp32s3-8m
cmake --build --preset esp32s3-8m-build
idf.py -B build-8m -p COMx flash monitor
```

VS Code/CMake 默认预设为 16MB；8MB 板必须显式选择 `esp32s3-8m`。16MB 分配为 4 MiB APP、6 MiB `bmslog` 和 5.875 MiB LittleFS；8MB 保持 2.5 MiB APP、2 MiB `bmslog` 和 3.375 MiB LittleFS。`flash` 会同时写入由 `data/` 生成的 LittleFS 镜像；切换 Flash 容量或分区表后必须完整执行一次 `flash`，日常仅改 C/C++ 时可用 `idf.py -B build-16m -p COMx app-flash`（8MB 时替换构建目录）。

### 回归测试

GPS 解析/测速和 Wi-Fi 启动交错测试可在 Linux/WSL 的仓库根目录运行：

```sh
g++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -Icomponents/gps -Icomponents/app_core/include \
  components/gps/gps_navigation.cpp tool/tests/gps_navigation_test.cpp \
  -o build-16m/gps_navigation_test
build-16m/gps_navigation_test

python3 tool/tests/run_network_test.py
python3 tool/tests/run_review_regression.py
python3 tool/font/check_ui_glyphs.py
```

两项测试都直接覆盖生产实现。固件构建能验证 ESP-IDF 集成，但 GPS 首次定位时间、天线、VBAT 备份域和实际测速精度仍需在室外无遮挡环境实测。

### 常见启动日志

- `bms_history: history ready: capacity=... stored=... pending=...` 是正常信息：分别表示循环区可容纳、已存和等待上传的记录数，不是报错。
- `network: STA address: ...` 表示已经取得地址；单次 `STA disconnected; retrying in ... ms` 表示尚未连上或链路断开，程序会按退避策略重试。
- 新版本不应再因并发启动持续出现 `wifi: sta is connecting, cannot set config` / `ESP_ERR_WIFI_STATE`。若烧录新固件后仍反复出现，请保留从 `clock Wi-Fi refresh window started` 前后开始的完整日志，以区分密码/信号问题和状态机问题。

热点名为 `ESP-GOGO-XXXXXX`，后缀为设备 SoftAP MAC 的后六位；热点默认密码为 `12345678`（可在网页修改）。Web 管理初始用户名 `admin`、密码 `admin8888`。

## 操作

- 时钟主页：启动器关闭时，长按切换天气/降雨预报；短按打开或切换启动器，启动器打开时长按进入选中应用，双击只收起启动器。
- 仪表应用：短按切换综合仪表、BMS、电芯和 GPS，双击返回主页。
- 设置应用：短按选择/修改，长按进入或退出编辑；双击可保存并退出。
- 相册应用：短按下一张，长按重新扫描图片，双击返回主页。
- NAS 应用：短按切换概览、系统趋势和存储页面；双击返回主页。
- 超长按进入深度休眠；自动关机默认 300 秒。

## 配置与安全

Wi-Fi、NAS、显示和其他用户设置保存在每块设备自己的 NVS 分区，因此多块板互不共享配置。普通刷写应用不会清除它们；`erase_flash` 或擦除 NVS 分区会恢复默认配置。

### 安全模型（适用边界）

本设备的安全设计面向**可信家庭局域网**，请勿暴露到公网或不可信网络：

- **Web 管理台为明文 HTTP + Basic Auth**。用户名密码经 Base64 编码传输，等同明文，同网段抓包可见。默认用户名 `admin`、密码 `admin8888`，首次配置后请立即在「管理与安全」页修改。
- **配置热点默认密码 `12345678`**，可在「网络连接」页修改（WPA2 要求 8-63 位）。
- **全部凭据明文存于 NVS**（Wi-Fi 密码、NAS 账号、InfluxDB Token、管理台密码）。当前未启用 Flash 加密 / NVS 加密，物理接触设备者可读出全部凭据，请避免提交重要账号。
- 管理台所有写操作（保存配置、上传/删除图片）都需要管理密码；Wi-Fi 扫描与状态查询同样需要认证。
- InfluxDB 上传与天气请求使用 HTTPS（证书束校验）；NAS 监控支持 WSS。

如需更高安全等级，可在 `sdkconfig` 启用 Flash Encryption 与 Secure Boot，但这会改变烧录流程，请先在备用板上验证。

更多细节见 [DX-GP22 GPS 行为与验证](docs/gps-dx-gp22.md)、[BMS 历史接入 Home Assistant](docs/home-assistant-bms-history.md)、[架构与扩展说明](docs/architecture.md)、[快速参考](docs/quick-reference.md)、[迁移状态](docs/migration-status.md) 与 [MIT License](LICENSE)。

## 开发计划

- 完成 DX-GP22 热启动保留、真实速度、弱信号恢复和天线/VBAT 的室外实测。
- 完成 Wi-Fi/BLE/GPS 共存、相册、相机与深度休眠的长时间稳定性和功耗验证。
- 增加 NAS 告警、长期历史趋势与可配置磁盘布局。

## 双 BMS 与本次分区升级

两块默认同名的 BMS 不必先在网页配置：先进入仪表连接第一块，长按约1秒并松手，自动记住当前设备的MAC并搜索另一块同名设备，扫描会排除当前设备；再次长按切回时会记住第二块的MAC。尚未连接第一块时会提示等待，另一块未开机时保持搜索，不会偷偷连回原设备。网页“仪表”仍可手工指定不同名称/MAC。长按切换1/2会保存选择，顶部显示编号；短按翻页、双击回首页不变。切换会清理旧电池曲线，不重启 GPS。BLE 设备信息会重试，状态流 12 秒不更新则自动断开重连。

取得设备信息后，每次连接只发送一次 `0x96` 启动状态流，随后接收保护板主动通知，不做两秒轮询，避免重复启动命令引发周期蜂鸣。首帧的 12 秒超时从启动状态流时开始计算。蜂鸣与断流恢复仍需上板验证，见 [BLE 周期蜂鸣修复说明](docs/bms-ble-beep-2026-09-20.md)。

仪表停更排查：已修正 BLE 并发时间戳误判超时，以及断开提交失败后丢失连接句柄的问题。仪表运行时每 30 秒记录收包、有效帧、主机响应与渲染进度，详见 [仪表停更诊断说明](docs/bms-instrument-stall-2026-09-20.md)。

历史区沿用 24 字节存储单元：16MB 构建的 6 MiB 最多 261,120 个单元，8MB 构建的 2 MiB 最多 87,040 个单元。核心字段逐帧记录；每串电压按每块 BMS 至少间隔 3 秒记录一组，16 串一组另占两个单元。按每秒一帧估算，16MB 约保留 **43.5 小时**，8MB 约 14.5 小时；这是记录间隔，不改变 BLE 接收或屏幕刷新频率。旧 24 字节记录及已确认上传游标保留，旧 512 KiB、2 MiB 历史迁移继续支持。当前解析仍面向 16 串，未扩展原有 24 个解析槽位。详见 [单体电压历史与 Grafana](docs/bms-cell-history-2026-09-20.md)。

**从旧分区布局升级时必须完整 flash；设备相册需要先备份。** 16MB APP 为4 MiB、BMS历史为6 MiB，LittleFS相较旧布局减少5.5 MiB并移至0xA10000（容量5.875 MiB）；8MB布局不变。完整flash会写入data生成的相册镜像，没有LittleFS自动迁移。升级前保留整片Flash备份，勿擦除NVS或bmslog。已经使用当前分区布局时，本次单体电压历史功能仅需更新应用，不需要重刷分区。旧布局迁移详见 [修复、迁移与上板验证说明](docs/bms-reliability-and-storage-2026-09-11.md)。

相机GPIO也统一在 `components/board/include/board_config.h` 维护，现有接线未改变：

| OV5640 信号 | ESP32-S3 GPIO |
|---|---|
| 电源控制 | GPIO3 |
| SCCB SDA / SCL | GPIO4 / GPIO5 |
| VSYNC / HREF / PCLK / XCLK | GPIO6 / GPIO7 / GPIO13 / GPIO15 |
| D0 / D1 / D2 / D3 | GPIO11 / GPIO9 / GPIO8 / GPIO10 |
| D4 / D5 / D6 / D7 | GPIO12 / GPIO18 / GPIO17 / GPIO16 |
| PWDN / RESET | 未连接（-1） |

未来开发只记录到 [开发备忘](docs/development-backlog.md)，本轮未实现这些应用。

## 天气、横屏与 NAS

显示方向可在仪表和网页设置里调整。相机在进入应用时按当前横竖屏方向显示。

天气沿用已保存的最后一次有效 GPS 位置。首次定位或移动约 1 公里后保存新位置，回到时钟页联网时查询区名和天气。区名通过 Nominatim 使用 OpenStreetMap 数据查找，坐标先按约 1 公里精度取整。区名缓存到设备，查询失败时仍可按 GPS 坐标获取天气。公共服务供个人设备低频使用，详见 [Nominatim 使用政策](https://operations.osmfoundation.org/policies/nominatim/)。天气 HTTPS 请求使用随固件打包的 GTS Root R4、ISRG Root X1 和 X2，并校验域名。

天气刷新成功后会在当前类别中更换壁纸，每类最多 6 张。天气码 1 和 2 使用多云壁纸，天气码 3 使用阴天壁纸。晴天、多云或阴天时，风速至少 40 km/h 或阵风至少 55 km/h 会使用大风壁纸。16 MB 应用内置当前轮换的壁纸，使用 `app-flash` 就可更新壁纸并保留 LittleFS 相册。要修改这些图片，先运行 `python tool/image/convert_weather_media.py`，再运行 `python tool/image/convert_weather_media.py --pack`。

NAS WebSocket 任务栈使用 PSRAM。组件固定到 Espressif 支持该选项的提交，任务创建失败后从 2 秒开始退避，最长 30 秒。故障日志会显示内部 RAM 和 PSRAM 的最大可用块，便于实机定位内存分配问题。

## 拓竹打印机

仪表短按打开启动器并切换到「拓竹打印机」，长按进入。横竖屏概览显示任务名、换料／调平等打印阶段、进度、剩余时间、预计完成时间、层数、喷嘴和热床的当前／目标温度、模型风扇，以及当前耗材来源。耗材与告警页显示 AMS Lite 四个料槽、当前进料槽、打印速度档位、打印机 Wi-Fi 信号和告警代码。耗材余量随打印机上报显示。短按切页，长按刷新，双击回首页。

保持仪表打开打印机应用并接入 Wi-Fi。在设备管理网页打开「拓竹打印机」，选择账号区域。中国大陆手机号账号输入 11 位手机号，点击「发送短信验证码」，再用收到的 6 位验证码登录。邮箱账号走邮箱验证码，也可以在对应区域粘贴访问令牌。打开打印机列表后选择已绑定的 A1 并保存。登录信息只保存在设备端，网页可执行退出登录来清除。管理台仍使用本地 HTTP 和原有管理账号，请在可信网络配置。

概览会从 Bambu Cloud 下载当前任务的盘面模型缩略图，适用于账号下经云端发送、具有盘面预览的任务。直读 SD 卡的任务、无缩略图的任务或下载失败时，概览自动把空间用于打印数据。网页「拓竹打印机」会显示缩略图当前状态。

云端接入参考 [BambuHelper](https://github.com/Keralots/BambuHelper/tree/b159675437c2843d1fd64f0dbe91b7a94ade4af6)，保留 [MIT 许可证](components/bambu_cloud/LICENSE.BambuHelper)。应用只接收状态并请求刷新，不控制打印作业。

串口使用 `bambu_cloud` 标签输出联网条件、任务是否有云端编号，以及缩略图请求结果。
