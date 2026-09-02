# ESP32-GOGO 性能优化建议

**日期**：2026-09-02　|　配套文档：`docs/code-review-2026-09-02.md`

---

## 零、先说结论

你的**基础配置已经调到顶了**，不用再折腾：

| 项 | 当前值 | 评价 |
|---|---|---|
| `CONFIG_COMPILER_OPTIMIZATION` | `PERF`（-O2） | ✅ 最优 |
| `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ` | 240 MHz | ✅ 最优 |
| `CONFIG_SPIRAM_SPEED` / `MODE` | 80M / OCT | ✅ 最优 |
| `CONFIG_ESPTOOLPY_FLASHFREQ` / `MODE` | 80M / QIO | ✅ 最优 |
| `CONFIG_ESP32S3_INSTRUCTION_CACHE_SIZE` | 32 KB | ✅ 最优 |

所以真正的空间在**软件层面**，其中有两个是"改动 1 行配置、收益立竿见影"的漏网之鱼，另外几个在渲染管线上。

**性能瓶颈排序（按实测收益估算）**：

1. 🔴 LVGL 字形缓存被完全禁用（`CONFIG_LV_CACHE_DEF_SIZE=0`）—— 中文 UI 每次重绘都重新解析字模
2. 🔴 `display_draw_rgb565` 逐行传输 —— 一张图 1,280 个 SPI 事务，改分块可降到 40 个
3. 🟡 LVGL 未启用 ESP32-S3 汇编加速（`CONFIG_LV_USE_DRAW_SW_ASM=0`）
4. 🟡 `LV_DEF_REFR_PERIOD=10` 与硬件能力不匹配 —— 100 FPS 意图 vs 33 FPS 上限，白烧 CPU
5. 🟡 主循环每帧无条件拷贝状态 + 构造 1.6KB 临时对象
6. 💭 `crc16` 逐位计算、相机 `taskYIELD()` 忙等

> **诚实声明**：以下收益数字是基于 SPI 时序与代码路径的**理论估算**，不是真机实测。每一条都附了验证方法，建议改一条测一条——尤其是前两条，改动小但收益大，值得先做。

---

## 一、🔴 启用 LVGL 字形缓存（投入产出比最高）

**位置**：`sdkconfig` → `CONFIG_LV_CACHE_DEF_SIZE=0`

**问题**：LVGL 9 的通用缓存大小为 **0**，意味着字体字形（glyph）缓存**完全关闭**。渲染每个汉字时都要：二分查找 glyph 索引 → 从 flash 读压缩位图 → 解压（4bpp→16bpp）→ 混合到 framebuffer。

你的项目有 4 个自定义中文字体（`lv_font_jkbms_16`、`lv_font_jkbms_12`、`lv_font_dashboard`、`lv_font_manrope_numeric`），一屏几十个汉字。时钟页 1Hz 刷新、BMS 页 2Hz、状态栏每次网络变动都重绘 —— **同一批字被反复解压**。

**修复**：

```
CONFIG_LV_CACHE_DEF_SIZE=16384      # 16 KB，先试这个
```

若内存宽裕可给 32768。缓存建议落在 PSRAM（默认 LVGL 内存走 `LV_MEM`）。

**预期收益**：文本密集页面重绘提速，估计 **2~5 倍**文本渲染速度。这是本次所有优化里性价比最高的一条。

**验证**：改前后各跑一次，用 `esp_timer_get_time()` 夹住 `app_ui_render()` 测耗时。

---

## 二、🔴 `display_draw_rgb565` 逐行传输 → 分块传输

**位置**：`components/display/display.c:228-235`（相册与相机共用这条路径）

```c
uint16_t* row = heap_caps_malloc(width * sizeof(uint16_t), ...);
for (int line = 0; line < height; ++line) {
    for (int column = 0; column < width; ++column) {
        row[column] = (uint16_t)((value << 8) | (value >> 8));   // 逐像素字节交换
    }
    result = esp_lcd_panel_draw_bitmap(panel_handle, x, y + line,
                                       x + width, y + line + 1, row);   // 每行一次事务
}
```

**为什么慢**：`esp_lcd_panel_draw_bitmap` 每次调用会重设窗口（列地址命令 + 行地址命令 + `0x2C` 写内存命令）+ 一次 DMA 数据传输，即**每行约 4 个 SPI 事务**。一张 240×320 的图：

- 当前：**320 行 × 4 = 1,280 个 SPI 事务**
- 每行只传 480 字节，而事务握手开销（CS 翻转、命令字节、DMA 描述符）相对固定 → **大量时间浪费在协议开销上**

**修复**（按 32 行分块，正好吃满现有 `max_transfer_sz = 15,360` 字节，**无需改 SPI 配置**）：

```c
constexpr int kRowsPerChunk = 32;

uint16_t* chunk = heap_caps_malloc(width * kRowsPerChunk * sizeof(uint16_t),
                                   MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
if (chunk == NULL) return ESP_ERR_NO_MEM;

for (int line = 0; line < height; line += kRowsPerChunk) {
    const int rows = MIN(kRowsPerChunk, height - line);
    for (int i = 0; i < rows * width; ++i) {
        const uint16_t v = pixels[line * width + i];
        chunk[i] = (uint16_t)((v << 8) | (v >> 8));
    }
    esp_err_t result = esp_lcd_panel_draw_bitmap(
        panel_handle, x, y + line, x + width, y + line + rows, chunk);
    if (result != ESP_OK) { free(chunk); return result; }
}
free(chunk);
return esp_lcd_panel_io_tx_param(io_handle, -1, NULL, 0);   // 排空队列
```

**预期收益**：事务数 1,280 → 40（**降低 97%**）。估算单图绘制从约 96ms 降到约 33ms —— **相册翻图与相机预览快约 3 倍**。

**注意**：
- 若 `width * kRowsPerChunk * 2` 超过 `max_transfer_sz`（15,360），需要同步调大 `bus_config.max_transfer_sz`。当前 `240 × 32 × 2 = 15,360` 正好卡在边界，安全。
- 字节交换这步可用 ESP32-S3 的 SIMD 批量处理，进一步提速（若 profile 后这步仍是热点）。

---

## 三、🟡 启用 ESP32-S3 的 LVGL 绘制汇编加速

**位置**：`sdkconfig` → `CONFIG_LV_USE_DRAW_SW_ASM=0`

ESP32-S3（Xtensa LX7）带 SIMD128/PIE 指令，Espressif 的 `esp_lvgl_port` 提供了针对性的绘制加速实现（fill、blend、ARGB 混合等像素热点）。

当前设为 `0` = 全部走通用 C 实现。

**修复**：启用 `CONFIG_LV_USE_DRAW_SW_ASM_CUSTOM`，并指向 esp_lvgl_port 提供的头文件（具体宏名以所用 `esp_lvgl_port` 版本为准）：

```
CONFIG_LV_USE_DRAW_SW_ASM_CUSTOM=y
CONFIG_LV_USE_DRAW_SW_ASM_CUSTOM_INCLUDE="esp_lvgl_port_disp.h"
```

**预期收益**：UI 填充/混合类操作提速，复杂页面（仪表、曲线图、NAS 趋势页）感知明显。

**风险**：依赖具体组件版本，若编译报错先确认 `managed_components` 里 `esp_lvgl_port` 的版本是否支持。

---

## 四、🟡 刷新周期与硬件能力对齐

**位置**：`sdkconfig` → `CONFIG_LV_DEF_REFR_PERIOD=10`

**算一笔账**：SPI 40 MHz，全屏 240×320×2 = 153,600 字节：

```
1,228,800 bit ÷ 40,000,000 = 30.7 ms  →  硬件上限约 32 FPS
```

而 `LV_DEF_REFR_PERIOD=10` 让 LVGL 每 10ms 唤醒一次遍历对象树（100 FPS 意图）。**多出来的 2/3 唤醒是纯浪费** —— 没有脏区域时不重绘，但对象树遍历、timer 处理、脏区计算的 CPU 开销是实实在在的。

对电池供电设备，这直接反映在续航上。

**修复**：

```
CONFIG_LV_DEF_REFR_PERIOD=33      # 约 30 FPS，与硬件上限匹配
```

若 UI 有平滑动效，取 20（50 FPS 意图，实际仍受 32 FPS 限制）折中。

**预期收益**：LVGL 任务的 CPU 占用显著下降，续航改善。代价是理论最高帧率从 100 降到 30 —— 但硬件本来就到不了 100，所以**实际没有画质损失**。

**验证**：改前后用 `vTaskGetRunTimeStats()` 对比 `lvgl_port` 任务的 CPU 占用率。

---

## 五、🟡 主循环：去掉每帧的无条件拷贝

**位置**：`main/main.cpp:810` 与 `826-831`

```cpp
for (;;) {
    ...
    Settings pending;                              // ← 810：每帧构造，约 1.6KB 清零
    ...
    snapshot.gps     = gps_state_copy();           // ← 826-831：每帧 4 次 mutex + 约 800 字节拷贝
    snapshot.weather = weather_state_copy();
    snapshot.nas     = nas_monitor_state_copy();
    ...
    bms_ble_data_copy(snapshot.bms);
}
```

**问题**：
- `Settings` 约 1.6KB，每帧（约 20ms）构造并清零一次 → 每秒约 80KB 的无谓 memset
- 四个 `*_state_copy()` 每帧都执行，但 **weather 每 30 分钟才更新一次、nas 每秒才更新一次** —— 绝大部分拷贝是白做的
- 每次拷贝都要 take/give 一次 mutex

**修复**（revision 门控 + 移出循环）：

```cpp
// 循环外：
static Settings pending;

// 循环内，只在 app_settings_take_pending 返回 true 时使用

// 状态采样改成先比 revision：
if (const uint32_t rev = gps_state_revision(); rev != snapshot.gps_revision) {
    snapshot.gps_revision = rev;
    snapshot.gps = gps_state_copy();
}
if (const uint32_t rev = weather_state_revision(); rev != snapshot.weather_revision) {
    snapshot.weather_revision = rev;
    snapshot.weather = weather_state_copy();
}
// nas / bms 同理
```

**预期收益**：主循环 CPU 开销下降。绝对数值不大（每秒几十微秒级），但这是**零风险改动**，顺手做了划算。

---

## 六、💭 其余可选项

| # | 位置 | 问题 | 建议 | 收益 |
|---|---|---|---|---|
| 7 | `display.c:257-260` | `display_clear()` 同样逐行，320 次事务，每次进出相册/相机都跑 | 同第二节，改 32 行分块 | 清屏快约 3 倍 |
| 8 | `display.c:145` | `buffer_size = 240*32`（32 行），全屏需 10 次 `draw_bitmap` | 改 80 行（4 次）或 160 行（2 次），同步调大 `max_transfer_sz` | **诚实说：只有约 3~8%**。因事务是异步排队的（`trans_queue_depth=10`），协议开销已被隐藏。主要收益是减少 LVGL 分块渲染时的裁剪区重算，复杂页面会略好。优先级低于前两项 |
| 9 | `bms_history.cpp:93-104` | `crc16` 逐位计算，每次 `append_record` 20 字节 = 160 次迭代；`scan_partition` 时 204 条记录 ≈ 32,640 次迭代 | 换查表法（256 项 × 2 字节 = 512 字节表） | 快 8~16 倍，启动扫描与每次落盘 |
| 10 | `camera_app.cpp:287` | `taskYIELD()` 只让给同优先级任务，**不真正让出 CPU 时间**；帧到齐时 core 0 持续 100% 占用 | 改 `vTaskDelay(1)` 或按目标帧率（15~20 FPS）显式节流 | 显著降低相机功耗，避免饿死低优先级任务 |
| 11 | `web_server.cpp:43` | `authorized()` 为读一个密码字段，复制整个 `AppSnapshot`（约 2.5KB），每个 HTTP 请求一次 | 只取 `Settings`，或提供专门的 `app_password_matches()` | HTTP 响应更快、httpd 栈压力更小 |
| 12 | `weather.cpp:195-199` | 任务栈 8192 且放在 **PSRAM**（`MALLOC_CAP_SPIRAM`），TLS 握手是栈密集型操作，走 PSRAM cache 比内部 RAM 慢 | 栈改内部 RAM，或至少提到 12288 | HTTPS 握手更快（PSRAM 访问延迟是内部 RAM 的数倍） |
| 13 | `sdkconfig` | 启用了 8 个 Montserrat 字体（8/10/12/14/16/20/24/36） | 核查实际用到的，禁用未使用的 | 属**空间**优化，减小固件体积与 flash 访问 |

---

## 七、测量方法（改一条测一条）

1. **UI 渲染耗时** —— 用 `esp_timer_get_time()` 夹住 `app_ui_render()`，或直接看 LVGL 的 FPS 计数。
2. **任务 CPU 占用** —— `vTaskGetRunTimeStats()`，重点看 `lvgl_port`、`bms_history`、`weather`、`camera`、`IDLE`。
3. **栈水位** —— `uxTaskGetStackHighWaterMark(NULL)`，尤其 `weather`（8192 跑 TLS）和 main task（`CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`，偏紧）。
4. **SPI 实际吞吐** —— 逻辑分析仪抓 CS 引脚，数一张图的传输次数与间隔，直接验证第二节的收益。
5. **内存** —— `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 与 `MALLOC_CAP_SPIRAM` 分开看，`log_scan_heap()` 已有现成代码可复用。

---

## 八、建议执行顺序

**第一批（改动小、收益大，今天就能做）**
1. `CONFIG_LV_CACHE_DEF_SIZE=16384` —— 1 行配置
2. `display_draw_rgb565` 改 32 行分块 —— 约 15 行代码
3. `display_clear()` 同改 —— 约 8 行代码

**第二批（需验证兼容性）**
4. `CONFIG_LV_USE_DRAW_SW_ASM_CUSTOM`（依赖 esp_lvgl_port 版本）
5. `CONFIG_LV_DEF_REFR_PERIOD=33`（需确认动效无肉眼可见劣化）

**第三批（零风险清理）**
6. 主循环 revision 门控 + `Settings pending` 移出循环
7. `crc16` 查表法
8. 相机 `taskYIELD()` → 帧率节流

---

## 附：本次审查纠正的一条误报

初步审查（子代理）曾报告"`app_ui.cpp:1790` 时钟页每帧重建 12~15 个 LVGL 对象"。**经复核此为误报** —— 代码里已有缓存守卫：

```cpp
// app_ui.cpp:1793-1798（启动器图标）
if (home.launcherIconAppId[slot] != appId ||
    home.launcherIconColor[slot] != colorValue) {
  rebuildLauncherIcon(home.launcherIcon[slot], appId, color);
  home.launcherIconAppId[slot] = appId;
  home.launcherIconColor[slot] = colorValue;
}

// app_ui.cpp:1760-1763（天气图标）
if (home.iconCode != iconCode) {
  home.iconCode = iconCode;
  rebuildWeatherIcon(home.weatherIcon, iconCode);
}
```

图标只在 ID 或颜色**变化时**才重建，写得很好。同理，前一份审查报告里"`app_ui.cpp` 约 40% 重复度"是针对**布局代码**的重复（状态栏、lv_bar 样式、环形缓冲等），与渲染性能无关，属可维护性议题。
