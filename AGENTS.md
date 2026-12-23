# ESP32-GOGO — 长期协作说明

本文是对历史 Codex 会话、项目内备忘和当前实现的脱敏摘要，不是逐字聊天记录。旧讨论与后来决定冲突时，以当前实现和用户最后一次明确决定为准；不确定时先核对代码与 `git history`，不要复活已经撤销的方案。

## 项目边界

- 这是基于 **ESP-IDF 6.0.2**、ESP32-S3 和 LVGL 的便携终端；应用代码不得重新引入 Arduino Core、PlatformIO 或 Arduino 封装。
- 旧版工程的协议、状态机、交互和时序是行为基准。重构时优先保持兼容，再替换底层实现。
- 主要组件在 `components/`，应用注册和资源生命周期集中在 `main/main.cpp` 的 `kAppModules`。新增应用应注册 `AppId` 和完整生命周期/网络/GPS 策略，而不是向分散的 `switch` 堆分支。

## 本机协作记忆：构建与配置（重要）

- 两代硬件已合并为同一工程，用板型选项区分：`components/board/Kconfig` 的 `BOARD_VARIANT`（`CONFIG_BOARD_VARIANT_GOGO` 一代带相机 / `CONFIG_BOARD_VARIANT_GOGO2` 二代无相机），默认值写在仓库根目录的 `sdkconfig.board-gogo.defaults` 与 `sdkconfig.board-gogo2.defaults`，由各 CMake preset 通过 `SDKCONFIG_DEFAULTS` 叠加。`components/board/include/board_config.h` 按该宏选择引脚。
- 维护三套用户可切换构建：二代 16MB 为 `esp32s3-gogo2-16m`（默认，`build-gogo2-16m/` + `sdkconfig.gogo2.16m`）；一代 16MB 为 `esp32s3-gogo-16m`（`build-gogo-16m/` + `sdkconfig.gogo.16m`，含 OV5640 相机）；一代 8MB 兼容为 `esp32s3-gogo-8m`（`build-gogo-8m/` + `sdkconfig.gogo`）。使用 CMake presets 或对应 `-B` 目录构建，不能混用。
- 后续固件构建/验证默认只构建 16MB 的 `esp32s3-gogo2-16m`，以节省时间；只改一代引脚、相机或相机页面时必须补建 `esp32s3-gogo-16m`。不因分区、存储或公共源码改动自动补验 8MB。8MB 配置和兼容性继续保留，只有用户明确要求时才构建/验证 8MB。
- `sdkconfig.*`、`sdkconfig.old` 是本机软件/板卡设置，不是普通源码，已被 `.gitignore` 忽略；`sdkconfig.board-gogo*.defaults` 是仓库内的板型默认项，可以提交。除非用户明确要求，**不要修改本机 sdkconfig、Flash 容量或分区表**。8MB 镜像刷到 16MB 板出现 `spi_flash` 容量警告是预期现象；要消除它请切换 16MB 构建，不要篡改 8MB 配置。
- 新增板型相关代码必须用 `#if CONFIG_BOARD_VARIANT_GOGO` / `#if CONFIG_BOARD_VARIANT_GOGO2`（或 `CONFIG_BOARD_MODEL`、`CONFIG_BOARD_AP_PREFIX`）分支，不要假设只有一种硬件；相机组件通过 `components/camera/CMakeLists.txt` 按 `CONFIG_BOARD_VARIANT_GOGO` 决定是否加入 `camera_app.cpp`（`REQUIRES` 必须保持无条件，避免 ESP-IDF 首次配置的 early expansion 丢失依赖），相机页面与注册项只在一代固件中出现。
- 先在 ESP-IDF PowerShell 环境导出 IDF；常用命令见 README。改 C/C++ 后可用 `app-flash`，但改分区/Flash 容量必须完整 `flash`。
- `.vscode/settings.json` 中的 IDF 安装路径、构建目录和 COM 口都属于机器本地状态。迁移电脑/目录后应按 README 重新选择环境，不能把旧绝对路径当作项目事实。
- 提交前不要提交 `build*/`、生成的 LittleFS 内容、设备日志、NVS 导出的凭据或真实 Wi-Fi/NAS/InfluxDB 密钥。

## 关键硬件与兼容性约束

- 板级 GPIO 的唯一事实来源是 `components/board/include/board_config.h`；接线说明须同步 README。
- 一代 GPS TX 使用 GPIO48。ESP-IDF 的 `uart_set_pin` 可能报告 GPIO48 reserved/unusable，但仍会完成 UART matrix 路由；这是已确认的良性警告。**保留** `BOARD_GPS_TX` 和 TX 路由，否则 PCAS 波特率/刷新率命令会失效。二代 GPS TX 为 GPIO2、RX 为 GPIO1、EN 为 GPIO42，按键为 RTC GPIO14；一代按键为 GPIO21、EN 为 GPIO41。
- `BOARD_GPS_EN`（一代 GPIO41、二代 GPIO42）是 DX-GP22 的低有效 ON/OFF 控制，不等同于切断 VDD。不能仅凭拉低它就断言 GPS 每次都是冷启动；热/冷启动还取决于模块 VBAT、RTC 与备份域的实际供电。
- NVS 命名空间 `bmsmon` 与既有键需要向后兼容；设置结构变更须升级/处理 `cfgVer`，不得破坏已有 Wi-Fi、管理账号、NAS 或历史上传配置。
- Web 管理台定位为可信家庭 LAN 内的 HTTP + Basic Auth。不得把真实凭据写入源码、文档或测试；身份字段改名时要给出旧 NVS/浏览器缓存的迁移说明。

## 无线与应用生命周期

- AP 与 STA 必须解耦。配置热点只由用户设置项控制，不能因 STA 刷新窗口结束、应用切换、Wi-Fi 扫描或保存配置而被顺带关闭；AP+STA 共存是受支持场景。
- 时钟/天气只按需开启 STA：激活时刷新，并约每 30 分钟打开刷新窗口；正常情况下 GPS/BLE 关闭。首页位置来自已保存位置/网络流程，不能为首页常驻开启 GPS。
- 四个仪表子页共同保持 GPS 与 BLE，STA 默认关闭；在这些子页之间切换不能重复启停 GPS，退出仪表后再关闭 GPS/BLE。
- NAS 应用持续使用 STA/WSS，GPS 关闭。设置、相册和相机不应擅自改变用户的 AP 开关。
- 最多保存 5 组 Wi-Fi；旧单组配置须自动迁移。断线优先尝试上次成功网络，不可见时选择已保存网络中信号最强者，并保持中文/UTF-8 SSID 可用。

## BMS 历史数据契约

- 用户最新决定：16MB 分配为 4 MiB APP、6 MiB `bmslog`、5.875 MiB LittleFS；8MB 为 2.5 MiB APP、2 MiB `bmslog`、3.375 MiB LittleFS。24 字节历史记录在 6 MiB 中最多 261,120 条，在 2 MiB 中最多 87,040 条。旧 512 KiB 及中间版 2 MiB 的迁移约束见 `docs/bms-reliability-and-storage-2026-09-11.md`，不得只改分区而遗漏迁移/游标。
- 仅仪表收到完整有效新状态帧时记录核心字段，没有额外固定 2 秒限速。约 1 条/秒时，6 MiB 约 72.53 小时，2 MiB 约 24.18 小时；实际取决于保护板通知频率和整扇区回收。
- 离开仪表后再利用可用网络补传 pending；只有 InfluxDB 成功响应后才能推进上传游标，失败记录需保留重试。更换/重命名 Bucket 不得擅自把已确认上传的数据重新标成 pending。
- InfluxDB 的 `device` tag 按保护板身份生成 `jk_bms_<规范化MAC>`，不能使用 GOGO 主机身份代替；对外文档和日志不得暴露不必要的真实设备标识。

## UI、性能和验证

- `components/ui/app_ui.cpp` 通过 `#include "ui_clock.cpp"`、`ui_bms.cpp` 保持**单一翻译单元**；它们与 `ui_fwd.h` 的声明和定义必须留在相同匿名命名空间。不要把它们改为单独 CMake `SRCS`，除非同时解决共享状态与辅助函数边界。
- 分页点是顶层固定组件：数量自动匹配当前应用页数，转场时位置不动，只切换当前高亮；各应用复用同一逻辑和动画。首页是明确特例，不显示分页点。
- 状态栏同样固定在顶层，统一中文标题、字体、颜色和右侧 Wi-Fi/GPS/BLE 图标；切页时标题只淡入淡出，不随内容横向滑动。
- UI 必须按 revision/新数据帧增量刷新，不能恢复每 250 ms 全页重绘。BMS 只在新状态时刷新，GPS 可约 100 ms，时钟/天气保持低频；曲线、Canvas 和静态网格无变化时不要重画。
- LVGL 浮点格式使用项目的 `setLabelPrintf()`，因为 LVGL 自带 printf 未启用浮点。优化构建下不要把三字节 `constexpr lv_color_t` 临时值直接传给 LVGL；沿用 `UiColor`/`lv_color_hex()`。Canvas/PSRAM 分配必须判空。
- 显示、BLE 通知和网络回调应保持非阻塞：回调只入队，耗时解析/上传在任务中执行。变更 Wi-Fi/BLE/GPS 生命周期时，检查应用切换、屏幕休眠和深度休眠路径。
- HTTP 服务栈保持 10 KiB 且位于内部 RAM：LittleFS 读取会临时关闭 Flash cache，从 PSRAM 栈发起读取会触发断言重启。不要再次把 httpd task stack 移到 PSRAM。
- 主任务仍为 8 KiB 内部栈。不要把多份 `Settings` 临时副本放进 `app_main`：曾使其常驻栈升至 4288 字节，与设置修改/保存的两层约1840字节栈叠加，存在越界风险。最后成功Wi-Fi配置保存保留独立、不内联函数；涉及此调用链时运行 `tool/tests/check_main_stack.py` 检查完整调用链预算，而不只看单个函数。
- NAS 消息、BLE 通知及 BMS 历史记录的大队列使用 `xQueueCreateWithCaps(..., MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)`，对应 `vQueueDeleteWithCaps`；只用于任务之间传递，不能挪到 ISR 或关闭 Flash cache 的路径。将这些队列改回默认内部 RAM 会加剧热点/HTTP 内存不足。历史写 Flash 的任务栈继续使用内部 RAM。
- 崩溃日志若提示设备与本机 ELF 的 SHA 不匹配，自动解析的函数名/行号不可信，不能据此认定具体崩溃调用点。需匹配固件产物或将该不确定性明确写入结论。
- 首页启动器关闭时长按进入降雨概率页；在降雨页双击回到时钟天气首页。启动器打开时长按进入选中应用；首页双击只收起启动器。仪表长按切换BMS，GPS保持运行。
- 当前 OV5640 相机要求 JPEG 帧缓冲在 PSRAM、帧大小 131072，并关闭直接 Camera PSRAM DMA；直接 DMA 曾造成 JPEG EOI 丢失。不要在未做实机长测时恢复其他 sensor driver 或改变这组设置。
- 先执行与改动匹配的最小验证：IDF build（默认 `esp32s3-gogo2-16m`，涉及一代/相机时加 `esp32s3-gogo-16m`）；GPS 修改运行 `tool/tests/gps_navigation_test.cpp`；网络修改运行 `tool/tests/run_network_test.py`。实机行为（GPS、BLE、Wi-Fi 共存、功耗、相机）必须明确标为待上板验证，不能以编译通过替代。
- 若受限环境使 Xtensa 链接不可用，可从 `build-check/compile_commands.json` 提取 flags 对相关 C++ 文件做 `-fsyntax-only`；报告该局限，不要声称完成整机构建。

## 协作方式

- 动手前检查 `git status`，尊重并保留用户已有改动；不要为了整理工作区而重置、覆盖或删除它们。
- 除非用户当次明确要求，不要执行 `git add`、提交或推送；修改留在普通“更改”中，由用户自行暂存和提交。历史上“自动暂存”的约定已被明确撤销。
- 对影响硬件行为、NVS 迁移、网络安全或分区布局的方案，先说明影响和验证要求。优先做小而可验证的改动，并把已知限制写入 README 或 `docs/`。
- 对外 README、接线图和产品文案统一使用通用名称 `ESP32-S3-WROOM`，不要重新加入原板卡厂商品牌。
