# ESP32-GOGO 项目长期备忘

## 构建配置约定（重要）
- 用户用 VSCode ESP-IDF 扩展维护**两个可切换构建**：`sdkconfig`（8MB + `partitions.csv`，对应 `build/`）与 `sdkconfig.16m`（16MB + `partitions_16m.csv`，对应 `build-16m/`）。切换靠换构建目录。
- `sdkconfig` 与 `sdkconfig.16m` 都在 `.gitignore`（第4、6行），**不受 git 管理**，本地 `sdkconfig.old` 是 ESP-IDF 自动备份。
- ⚠️ 用户把 `sdkconfig` 视为「软件设置」而非代码。**不要为消除 `spi_flash` 尺寸警告去改 flash-size/分区表**——那是用户有意为之（刷 8M 固件到 16MB 板会出现该警告，想消除就切到 16M 构建）。只改代码（`*.c/*.cpp/*.h`），别动 sdkconfig。

## 代码审查整改结论（2026-09-02）
- 登录密码已由硬编码 `CZZ` 改为 Web 配置页「安全」面板可改（默认 `admin`）。
- Web 配置页：新增「屏幕休眠」选项；「自动休眠」已改名为「自动关机」（与设备固件同步）。
- 已删除 `test_jk_protocol.cpp` 及 `bms_protocol/test/`（jUnit 单测，仅 `idf.py ut` 编入，不影响固件）。

## app_ui.cpp 拆分（2026-09-02）
- 单 TU 方案：活动 `app_ui.cpp` 用 `#include` 嵌入 `ui_clock.cpp`(主页/时钟/天气/降雨) / `ui_bms.cpp`(BMS/电芯) / `ui_fwd.h`(前向声明)，三个 include 全部放在第一个匿名命名空间 `ns115` 内（前向声明与定义必须同作用域，否则 C++ 报 ambiguous 重载）。`CMakeLists.txt` 的 `SRCS` 仍只列 `app_ui.cpp`，无需改构建。
- 沙箱 Xtensa 链接器会崩（`0xC0000409`），验证用 `build-check/compile_commands.json` + `g++ -fsyntax-only`（只语义分析不链接）。已沉淀为技能 `cpp-tu-split`。

## 运行期三警告处置（2026-09-02）
1. spi_flash 尺寸不符：8MB sdkconfig 刷 16MB 板 → 用户有意保留（切 16M 构建消除）。**已回退我误改的 sdkconfig**。
2. gallery clear display ESP_ERR_NO_MEM：`display.c` `display_clear()` 改为常驻静态 15KB DMA 缓冲（不再运行时 malloc），已 -fsyntax-only 通过。
3. uart GPIO 48 not usable（关键修正）：`BOARD_GPS_TX=GPIO_NUM_48` 是 README 明文规定的 GPS TX 脚（MCU→模块 RXD），**GPIO 48 在 ESP32-S3 上可用作 UART 输出**。GPS 的回报率(PCAS02)/波特率(PCAS01)设置正是走 `gps.cpp` 的 TX（`uart_write_bytes`）。ESP-IDF `uart_set_pin`(uart.c:1014-1022) 打印该警告只是「GPIO 预留记账冲突」——48 属 VDD_SPI strapping 组被 ESP-IDF 预先标记 reserved，但函数仍 `return ESP_OK` 并完成 GPIO matrix 路由，**TX 照常工作，警告纯属良性**。我曾误判「48 不能当 TX、命令从未送达」并把 TX 改成 `UART_PIN_NO_CHANGE`，那反而废掉了改回报率/波特率的能力——**已回退为 `uart_set_pin(..., BOARD_GPS_TX, ...)`**。结论：保留 GPIO 48 的 TX 路由，警告可忽略（要彻底消掉可 `esp_gpio_revoke(BIT64(48))` 再 set_pin，但需引私有头 `esp_private/esp_gpio_reserve.h`，应用代码不划算，故保留良性警告）。
