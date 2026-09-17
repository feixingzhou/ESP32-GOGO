> 历史审查基线：本文描述 2026-09-07 时的问题，代码行号可能已移动。2026-09-11 修复 R01～R04、R06～R12，R05 按用户要求保留。当前实现、分区和验证参见 [本轮交付说明](bms-reliability-and-storage-2026-09-11.md)。旧 probe 入口现转调正确行为回归。

# ESP32-GOGO 代码质量审查与后续开发建议

审查日期：2026-09-07。基线：`eb218e4` 及当前工作区。平台：ESP-IDF 6.0.2、ESP32-S3-WROOM、LVGL，默认验证 16MB 构建。

**结论：项目已经有较好的组件划分和资源策略，适合继续迭代；当前最需要补强的是异常路径、配置生效和数据完整性。此次列出 12 项主要问题，其中 7 项通过主机复现脚本验证，另外 5 项有明确代码路径或 API 语义依据。建议先修鉴权、电芯数据、BLE 退出和热点密码，再扩展玩法。**

本次只新增这份报告与审查复现脚本，没有修改固件源码、配置或分区，没有暂存、提交、推送或烧录。开始时已有暂存的 AGENTS.md 和未暂存的 README.md，均保留。

## 1. 范围与验证结果

审查覆盖应用注册与切换、休眠路径、BLE 收包与 JK 协议、历史 Flash 与 InfluxDB 上传、Wi-Fi、Web 管理、NAS、GPS、配置存储，以及相机、相册和 UI 的关键资源/刷新路径。没有逐行审计第三方依赖、生成字体及全部前端代码，也没有读取设备凭据或连接真实服务执行攻击性验证。

| 验证 | 结果 | 能证明什么 |
|---|---|---|
| 导出本机 IDF 后运行 `idf.py -B build-16m build` | 通过 | 当前构建目录的增量构建成功；不是清空目录后的全量构建 |
| 固件容量检查 | APP `0x21cbc0`，约 2.11 MiB；APP 分区剩余约 40% | 当前镜像容纳得下；不能据此推断运行时堆内存充足 |
| 原有网络启动交错测试 | 通过 | 已覆盖的启动、配置失败及部分事件交错场景正常 |
| 原有 GPS navigation 回归测试 | 通过 | 已覆盖的解析、测速、过期等逻辑正常 |
| 新增审查复现脚本 | 7 项现象均复现 | 验证相关生产函数在指定输入/调度下的行为 |
| ASan / UBSan | 上述主机测试未报告异常 | 仅限测试执行路径，不代表固件没有并发或内存问题 |
| 实机、真实 HTTP/TLS/无线共存、功耗与相机长测 | 未执行 | 相关行为仍需上板验证 |

主机测试通过 WSL 运行。复现脚本位置：[review_probes_20260907.py](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/tool/tests/review_probes_20260907.py)。在 WSL/Linux 的仓库根目录执行 `python3 tool/tests/review_probes_20260907.py`，产物写入 `build-16m/review-20260907/`。

脚本提取生产函数，或直接编译生产源文件，只替换 SDK 依赖。它是**缺陷现象复现**：断言成功表示当前问题仍存在，修复后应将其改造成期望正确行为的回归测试。它没有模拟真实无线时序或真实 HTTP 字节流。

## 2. 主要问题

P1：建议下一轮优先修复，涉及鉴权、错误数据或明确的无线生命周期问题。P2：有特定触发条件的功能、完整性或性能问题。

| 编号 | 优先级 | 问题 | 证据 |
|---|---|---|---|
| R01 | P1 | 鉴权失败发送 401 后仍执行受保护逻辑 | 主机复现 + 本机 SDK 源码 |
| R02 | P1 | 低压/异常电芯被删除，串数和压差反而变正常 | 主机复现 |
| R03 | P1 | BLE 建连途中退出仪表，迟到的连接仍可能启用通知 | 代码路径 + NimBLE API |
| R04 | P1 | 已开启热点修改密码，运行中的 AP 仍使用旧密码 | 主机复现 |
| R05 | P2 | NEW_32S 只遍历 24 个电芯 | 主机复现 |
| R06 | P2 | 设备信息响应丢失后不再重试，仪表可能一直无数据 | 主机复现 |
| R07 | P2 | 32 字节 SSID 被截成 31 字节 | 主机复现 |
| R08 | P2 | 多个完整 BMS 帧被最新快照合并，历史少记 | 主机复现 |
| R09 | P2 | 同一秒的多个历史样本在 InfluxDB 中覆盖 | 代码 + InfluxDB 数据模型 |
| R10 | P2 | 修改 NAS 地址或账号后，已有连接不会重建 | 代码路径 |
| R11 | P2 | 每轮主循环重复通知 NAS 任务，破坏空闲轮询节奏 | 代码路径 |
| R12 | P2 | NAS 磁盘列表缩短后，消失的磁盘仍显示旧在线状态 | 代码路径 |

### R01：鉴权结果与发送结果混用

位置：[web_server.cpp:66](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/web/web_server.cpp:66)，调用例：[web_server.cpp:257](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/web/web_server.cpp:257)。

`require_basic_auth()` 在鉴权失败时返回 `httpd_resp_sendstr()` 的结果。发送 401 成功也返回 `ESP_OK`，调用方的 `!= ESP_OK` 判断因此无法阻止后续处理。复现中，同一个未授权请求先发送 401，然后执行了受保护页面发送路径。

影响包括首页、状态、存储、图片列表和 Wi-Fi 扫描及其旧接口。扫描路径还会操作无线驱动。真实连接上可能产生重复响应并发送受保护内容；普通浏览器是否展示第二段内容不影响这个控制流缺陷成立。上传、删除、重命名和设置接口另用 `authorized()`，本次没有证明这些写接口存在同样绕过。

建议把“是否授权”与“拒绝响应是否发送成功”分开，例如先判断 `authorized()`，失败时发送一次拒绝响应并立即返回。回归标准：缺失/错误凭据时，处理函数不读业务数据、不扫描、不发送第二份响应；有效凭据正常。

### R02：用电压阈值决定电芯是否存在，会隐藏异常

位置：[jk_protocol.cpp:49](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_protocol/jk_protocol.cpp:49)。

只有 2000～5000mV 的电芯会被压入紧凑数组。构造四串 `[3.3, 1.9, 3.3, 3.3]V` 的有效校验帧，当前结果为 `3S`、压差 `0mV`，并且整帧仍标为有效。后面的电芯编号还会前移。

这会让仪表和历史数据遗漏最需要观察的低压、采样异常或断线状态。问题是显示和记录失真；并不表示本机代码改变了保护板自身保护行为。

建议按对应协议的启用位图/串数确定电芯槽位，保留原始编号；把“电芯存在”“测量有效”“数值越界”分开。异常值应明确显示或令测量无效，不能静默删除后继续报正常压差。验证 1.9V、0V、异常高值、未启用槽位及中间槽位异常。

### R03：停止扫描不能取消正在建连

位置：[bms_ble.cpp:365](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_ble/bms_ble.cpp:365)、[连接回调:274](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_ble/bms_ble.cpp:274)、[订阅完成:86](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_ble/bms_ble.cpp:86)。

触发顺序是：发现广播并调用 `ble_gap_connect()` → 连接完成前退出仪表 → 因尚无 connection handle，stop 只执行 `ble_gap_disc_cancel()` → 迟到的 CONNECT 回调继续服务发现与订阅。连接/订阅回调没有检查 `enabled`，最后可重新置 `connected=true`。

NimBLE 为正在进行的连接提供独立的 `ble_gap_conn_cancel()`；终止已建立连接又是另一条 API。本机 SDK 声明与[官方 GAP 文档](https://mynewt.apache.org/latest/network/ble_hs/ble_gap.html)一致。

建议显式维护扫描、建连、发现、已订阅状态；stop 取消 pending connect，所有迟到回调核对启用状态和连接代次，不再接受已结束会话。实机反复测试“发现目标后立刻回首页”，确认首页没有残留连接和通知。

### R04：热点密码只更新了内存，未更新运行中的 AP

位置：[network.cpp:516](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/network/network.cpp:516)、[AP 配置条件:423](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/network/network.cpp:423)。

`network_apply()` 更新 `ap_password`，但无线已经启动且 `had_ap=true` 时不会调用 `configure_ap()`。复现中二次 apply 返回成功，驱动保存的仍是旧密码。

用户看到配置已保存，却无法用新密码重新接入；旧密码可能持续有效，直到 AP 重新配置或设备重启。

建议单独检测 AP 凭据变化，并实际更新驱动配置。修改密码可能要求客户端重新连接，这是用户主动改密码的合理影响；普通 STA 刷新、切应用和不涉及 AP 的保存仍应保留热点。验证旧客户端、新密码重连、旧密码重新认证失败，以及 AP+STA 共存。

### R05：32S 布局实际只解析前 24 串

位置：[jk_protocol.cpp:49](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_protocol/jk_protocol.cpp:49)。

电芯循环固定为 `<24`，随后才判断 `NEW_32S` 并处理其他字段偏移。复现中 32 个槽位都有数据，第 32 串为 3.0V，其余为 3.3V，结果仍是 24 串、压差 0mV。使用不超过 24 串的保护板时，这个特定缺陷通常不会暴露。

建议先确定布局，再分别遍历 24/32 个槽位，并与 R02 一起保留槽位编号。作为交叉参考，[syssi 的 JK BLE 实现](https://github.com/syssi/esphome-jk-bms/blob/main/components/jk_bms_ble/jk_bms_ble.cpp)也按布局区分槽位数量；它是独立实现，不代替具体保护板固件的实测帧依据。回归至少覆盖 24S、32S、第 25/32 串异常。

### R06：设备信息请求缺少超时重试

位置：[main.cpp:684](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/main/main.cpp:684)。

0x97 发送成功后 `bms_info_request_sent=true`。如果没有收到有效设备信息，后面两个超时分支都要求 `has_info=true`，因此永远到不了。用已连接、写入成功、始终无信息响应的条件模拟 60 秒，仅发出一次请求。

建议对“等待设备信息”与“等待首个状态”分别设置超时、有限重试和失败重连。写入 API 成功不代表对端已经正确响应。验证响应丢失、校验失败、迟到响应和重新连接。

### R07：恰好 32 字节的 SSID 被截断

位置：[network.cpp:138](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/network/network.cpp:138)。

应用层允许 `ssid[33]` 保存 32 字节字符串，但写入驱动 `ssid[32]` 时用了 `strlcpy()`，为 NUL 留一字节后只能复制 31 字节。复现明确得到输入 32 字节、驱动接收 31 字节；UTF-8 名称在此边界还可能被截断到字符中间。

建议对驱动固定长度字段按协议长度复制；应用层字符串仍保持 NUL 终止。验证 31/32 字节英文及恰好 32 字节 UTF-8。密码字段也应核对满长格式，后端验证应以字节数为准，不能只依赖网页 `maxlength`。

### R08：最新快照不能保证每个解析成功的帧都记录

位置：[bms_ble.cpp:198](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_ble/bms_ble.cpp:198)、[main.cpp:880](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/main/main.cpp:880)。

解析任务反复覆盖 `latest_data` 并递增 revision；主循环只判断 revision 是否不同，最多调用一次 `bms_history_record()`。复现直接调用生产解析函数连续送入两个完整有效帧，再执行生产消费代码，得到“解析 2 帧，记录 1 帧”。

因此突发通知、任务积压或主循环暂时阻塞会造成静默少记；历史写入队列的 dropped 计数捕获不到此前已被快照覆盖的帧。分别读取 revision 和数据也不是一个原子快照，存在版本与数据错配窗口。

建议 UI 继续只取最新快照；在完整状态解析成功的位置，向独立记录队列投递包含数据、采集时间、BMS 身份和会话代次的事件，由存储任务写 Flash。记录资格应在事件生成时确定，维持“仅仪表运行期间记录”的契约。验证多帧突发、主循环暂停、退出仪表及队列满时的准确计数。

### R09：秒级时间戳会合并同秒样本

位置：[记录时间:677](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_history/bms_history.cpp:677)、[写入精度:423](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_history/bms_history.cpp:423)。

记录用 `time(nullptr)`，上传指定 `precision=s`。同一个 BMS 若在一秒内记录两条不同状态，其 measurement、device tag 和 timestamp 相同。InfluxDB 对这种同键数据合并字段，冲突字段取新值，HTTP 204 不代表保留了两个独立采样点。[InfluxDB 官方重复点说明](https://docs.influxdata.com/influxdb/v2/write-data/best-practices/duplicate-points/)

实际约 1 帧/秒时不一定经常发生；更高通知频率、边界抖动或时间回拨会触发。R08 修好后，这个问题会更容易暴露。

建议设计稳定且可重试的唯一时间键：新格式保存更细采集时间及必要序号，旧格式保留读取兼容。仅把 URL 改成毫秒精度无法找回已经丢失的亚秒时间；临时改成上传时刻会破坏历史时间和重试幂等性。不要为每条记录添加独一无二的 tag。修改 20 字节持久化布局前必须做版本与容量设计，此次没有修改。

### R10：NAS 新地址/账号不会替换已有客户端

位置：[nas_monitor.cpp:230](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/nas_monitor/nas_monitor.cpp:230)、[设置入口:274](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/nas_monitor/nas_monitor.cpp:274)。

`nas_monitor_set_settings()` 仅复制设置和通知；worker 仅在 `!client` 时创建连接。NAS 保持激活、Wi-Fi 正常且新配置仍完整时，修改 URL、用户名或密码不会销毁旧 client，现有连接以及其自动重连仍持有旧参数。

建议由 NAS worker 比较“当前配置”与“已应用配置”，相关字段变化时安全 stop/destroy/recreate，并清除旧服务器样本的有效标志。验证在线改地址、旧密码失效后改密码、连续保存及服务端拒绝认证。

### R11：NAS 的重复通知抵消了空闲等待

位置：[main.cpp:296](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/main/main.cpp:296)、[main.cpp:299](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/main/main.cpp:299)、[nas_monitor.cpp:281](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/nas_monitor/nas_monitor.cpp:281)。

主循环每轮都会调用 `nas_monitor_set_active(true/false)`，setter 无论值是否变化都发送任务通知。worker 的 1000ms/250ms `ulTaskNotifyTake()` 会因此提前返回。尤其非 NAS 页面，worker 每次醒来还会复制设置、复制状态、publish 并递增 revision。

代码能确认存在额外唤醒和无变化发布；实际 CPU 占用及电流增加多少尚未测量。按主循环的 20ms 等待估算，空闲通知可能接近每秒几十次，并非注释期望的每秒一次。

建议使用 `active.exchange(value)`，只在状态变化时唤醒；配置变化另发通知；离线状态无变化时不 publish。实机对比首页空闲时任务唤醒、revision 增长和电流。

### R12：NAS 磁盘减少后，尾部旧条目未清空

位置：[nas_monitor.cpp:78](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/nas_monitor/nas_monitor.cpp:78)、[磁盘循环:120](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/nas_monitor/nas_monitor.cpp:120)。

解析从上一份状态复制，磁盘数组某个索引缺失时直接 `continue`。如果服务端先报三块盘，后续完整快照只报两块，第三块盘的 online、名称、容量会一直保留。

建议明确服务端消息是全量还是增量。若为全量快照，解析 `disks` 前清空磁盘槽位；若为增量更新，应使用稳定磁盘 ID 和明确删除事件，不能仅按数组位置保留。验证 3→2→0 块盘和盘序变化。这个问题的触发前提是服务端确实以缩短数组表达磁盘消失，需与采集服务协议核对。

## 3. 其他改进点与待验证风险

**把持久化、运行时、界面快照的配置职责分清。** Web 用旧快照构造整份 Settings，主循环异步应用；连续请求可能在第一份尚未发布前再次从旧状态构造，覆盖前一次修改。`pending_network_changed` 也直接赋值而非累积。建议用单一配置管理入口，按字段补丁或版本号合并，统一持久化及生效确认；增加“连续两个不同设置请求”测试。[app_state.cpp:48](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/app_core/app_state.cpp:48)

**BMS 身份需要绑定到采样事件。** 当前记录时才查询“此刻连接的 peer”；断开回调会清零地址，身份不可用、注册表满或保存失败又会退回旧 GOGO tag。已经成功解析的帧在断连与消费交错时，可能带错身份。建议旧记录继续兼容旧 slot，新记录携带解析会话身份，无法归属时显式计数/保留待处理，不静默伪装成主机来源。[bms_history.cpp:164](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/bms_history/bms_history.cpp:164)

**为 BMS/NAS 加入数据新鲜度。** 当前“连接仍在”不等于“采样仍在更新”。应分别呈现未连接、等待首帧、正常、数据过期和重试中，并在重连后避免立即把上一会话的数值作为实时值显示。GPS 已有 expire 处理，可借鉴其职责划分。

**Web 扫描也应通过 network 组件协调。** 它直接清扫描结果、切模式和扫描，绕开 network 的 radio_lock，与自动故障转移扫描共享驱动结果列表。具体故障交错尚未复现；建议统一扫描所有权和请求队列，覆盖“网页扫描与断线重连同时发生”。[web_server.cpp:488](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/web/web_server.cpp:488)

**文件名边界不一致。** Web 允许 64 字节文件名，却额外拼接 `.part`；当前 LittleFS 单个名称上限为 64，60～64 字节的最终文件名会生成超长临时名。相册完整路径缓冲只有 80 字节，也无法容纳所有 Web 允许的名称。建议临时名独立生成，集中定义文件名与路径容量并回归最长名称；这无需修改分区或 Flash 容量。[上传路径:377](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/web/web_server.cpp:377)、[gallery.cpp:16](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/gallery/gallery.cpp:16)

**相机引脚尚未集中到板级配置。** DVP 和电源 GPIO 仍硬编码在 camera_app.cpp，违反当前“board_config.h 是唯一 GPIO 来源”的维护约定。建议只做符号搬迁并同步接线文档，保持 GPIO 数值、JPEG、PSRAM 和 DMA 配置完全一致。[camera_app.cpp:24](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/camera/camera_app.cpp:24)

**NAS 回调职责可以再收窄。** WebSocket 回调直接 cJSON 解析和发布，还未按约定做到回调只入队；分片处理也应明确排除 ping/pong 等控制帧，验证控制帧插入分片消息的情况。建议完整消息交给解析任务，保留长度限制，并为数字字段做有限值/上下界校验。[nas_monitor.cpp:153](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/nas_monitor/nas_monitor.cpp:153)

**清理不会再成立的注释，控制进一步拆分范围。** Settings 的相机注释仍描述 RGB565 避免 JPEG 解码，与现实现不一致。NAS 趋势页面也仍每次 render 重画曲线，适合按新采样和坐标范围变化更新。UI 约束较多，继续拆文件前先处理共享状态边界；保持现有单一翻译单元，不直接把 ui_clock.cpp、ui_bms.cpp 加进独立 SRCS。

**Flash/NVS 故障测试比继续堆正常路径测试更有价值。** 建议模拟写一半断电、扇区轮转中断、上传成功后游标尚未 checkpoint 就复位、身份注册保存失败、NVS 空间不足。配置初始化遇到特定 NVS 错误会整区擦除，可能连身份/上传元数据一起丢失；应有可见恢复策略和备份说明。[app_storage.cpp:34](C:/Users/Escape/Desktop/CodeWork/ESP32-GOGO/components/storage/app_storage.cpp:34)

## 4. 做得好的部分，应继续保持

- `kAppModules` 集中了应用生命周期、网络和 GPS 策略，新增应用有清晰入口。
- Wi-Fi 主路径有串行化的配置/连接事务，且已有确定性的启动交错测试；AP 与 STA 的解耦方向正确。
- GPS 校验、时效、GNSS 时间积分与显示平滑分离，已有可运行的主机回归测试。
- BLE 通知先入队再解析；历史记录和上传放在独立任务；UI 用 revision 增量更新，方向正确。
- 历史区包含 CRC、环形扇区和上传游标；上传失败保留 pending，成功 checkpoint 降低 NVS 写频率。
- HTTP 栈保留内部 RAM，关键 Canvas/PSRAM 分配有判空；相机 JPEG/PSRAM 配置保留已验证组合。

9 月 2 日旧报告中的“空相册先暂停 UI”“唤醒首次释放误判”“BLE 初始化失败不清理”等问题在当前实现已有对应处理，本次没有将旧结论原样重复列为现存缺陷。强制删除超时任务等兜底路径仍值得长期实机压力测试。

## 5. 建议的修复顺序

| 阶段 | 内容 | 验收重点 |
|---|---|---|
| 第一轮：结果可信、退出可靠 | R01～R07；先补期望正确行为的回归测试 | 未授权无副作用；异常/32S 电芯不丢；热点密码实际生效；BLE 各阶段退出后无残留 |
| 第二轮：历史完整 | R08、R09、样本身份与配置更新管理 | 解析/入队/写入/上传计数可对账；断电可恢复；重试不产生不同时间键；旧记录可读 |
| 第三轮：后台安静 | R10～R12、数据过期、扫描协调、NAS 回调入队 | 首页无高频空转；NAS 改配置可生效；断流和磁盘消失可见 |
| 第四轮：上板回归 | 应用切换、屏幕休眠、深度休眠、无线共存、相机长测 | 编译和主机测试之外的真实行为通过 |

第一轮多数可保持现有配置/分区与 NVS 键不变。历史格式或配置结构的改动必须先设计兼容和版本，再实施；发布级公共源码或存储变更按风险补验 8MB。本次没有做 8MB 构建，因为交付仅为审查材料。

## 6. 后续有哪些好玩的开发方向

下面是基于现有硬件和代码的产品构想，复杂度为相对估计，尚未做完整可行性验证。优先选择能把现有传感数据变成有用反馈的功能。

| 方向 | 用户能玩到什么 | 首版最小范围 | 相对复杂度 |
|---|---|---|---|
| **骑行结束自动总结** | 回家显示“本次骑行卡片”，查看距离、时长、能耗、温升和电芯表现 | 会话边界、Wh 积分、Wh/km、峰值与结束摘要；先不做地图 | 中，最推荐 |
| **充电过程可视化** | 看充入能量、功率变化、温度、压差和预计结束时间 | 手动进入充电应用，功率/温度/压差趋势；估时标明依据 | 中，推荐 |
| **桌面数字宠物** | 天气改变场景，按键喂养，骑行结束解锁装饰，充电时“睡觉” | 少量精灵动画、心情和本地状态；只在对应应用运行 | 低～中，娱乐性强 |
| **家庭状态小看板** | 出门前看门窗、温湿度、NAS 备份或打印任务进度 | 服务端统一提供几项只读状态，设备显示及翻页 | 中 |
| **返航方向与路标收藏** | 一键保存起点，显示距离和运动中的返航箭头 | 单个目标点、直线距离与方位；后续再加轨迹回放 | 中 |
| **延时摄影小摆件** | 拍云、植物、桌面搭建过程 | 固定间隔保存 JPEG、配额和手动启停，浏览器下载后合成 | 中～高 |
| **网页表盘与主题包** | 上传天气场景、主题色和数字样式，像换表盘一样换皮肤 | 主题 manifest + R565 资源 + 预览；先只开放有限布局参数 | 中 |
| **设备体检/挑战模式** | 查看搜星进度、BLE 重连耗时、历史队列和内存；一键跑切换压力场景 | 只读诊断页、事件计数、脱敏导出，方便自己排障 | 低～中，开发收益高 |

**我会先做“骑行总结 + 桌面数字宠物”。** 前者让 BMS/GPS 组合形成完整体验，后者最适合桌面摆设；宠物还可以展示上一次骑行卡片或今日天气，使两个用途自然连接。做完数据完整性修复，再开始依赖历史的能耗计算。

骑行总结首版可用功率按时间积分得到 Wh，再除以有效里程得到 Wh/km；断连、过期、停车和充放电方向要有明确规则。先给实测统计，积累数据后再加入续航估算。现有 bmslog 没有轨迹字段，不能直接从当前历史恢复路线；会话摘要/轨迹需要单独设计存储。

充电应用需要自己的生命周期：BLE 保持、GPS 关闭，联网按明确上传策略开启。当前“只在仪表记录”的契约需要在决定开发该应用时有意识地扩展。温升、充电完成及估时应作为观察与提示，数据过期时不继续倒计时。

返航箭头可以先利用运动时 GPS 航向；现有硬件没有在板级配置中声明磁力计，因此静止时不能承诺指南针体验。延时摄影优先复用现有 JPEG 捕获链，保持当前相机 DMA/缓冲配置，先限定张数与存储空间，再考虑网络上传。

家庭看板可先让家庭服务器/NAS 汇总信息，设备处理简单消息和界面；新增应用仍注册到 `kAppModules`，明确 STA、BLE、GPS 策略。数字宠物不应为了装饰动画恢复全页高频重绘，也不应额外常开无线。

暂时放到后面的方向包括完整离线地图、大规模持续录像、固件无线升级和复杂本地视觉识别：它们分别牵涉地图资源与交互、存储吞吐与寿命、分区/回滚，以及算力与内存。尤其无线升级应先核对 APP 布局和回滚方案，不能把它当作增加一个网页按钮就完成的功能。本次不改变现有分区。
