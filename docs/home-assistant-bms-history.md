# JK BMS 历史数据接入 Home Assistant

本固件采用“本地循环记录 + InfluxDB 批量补传”，不使用 MQTT。原因是这些数据需要保留采集时刻：设备离线数小时后再把 MQTT 状态发给 Home Assistant，Home Assistant Recorder 通常会把它们记在上传时刻，无法还原原始曲线；InfluxDB 的写入 API 可以携带每条样本的原始时间戳。

## 固件行为

- 只在 JK BMS 仪表应用运行时记录；退出仪表或进入休眠时停止采样。
- 每收到一帧有效的 JK 状态数据，就记录总电压、功率、SOC、电池温度 1、电池温度 2、MOS 温度和最大单体压差，不对这些核心字段另做降频。
- 每串电压单独按每块 BMS 至少间隔 3 秒记录一组；BLE 接收与屏幕显示仍使用每帧新数据。没有新有效帧时不生成历史点。
- `bmslog` 在 16MB 构建中占 6 MiB，按核心数据每秒一帧、16 串电压每 3 秒一组估算约保存 43.5 小时；8MB 构建占 2 MiB，约 14.5 小时。页面存储/待上传条数按 24 字节单元计数，16 串电压组额外占两个单元，不等于原始状态帧数。
- 写满后按 4 KiB 扇区循环覆盖最旧记录。还没成功上传就被覆盖的记录计入“丢弃”。
- 设备时间早于 2024-01-01 时不记录，避免产生错误时间轴。正常情况下 RTC 深睡保持、GPS RMC、首页 SNTP 都能校时。
- 退出仪表返回首页时立即开启一次 Wi-Fi 上传窗口；以后每次首页定时联网或进入持续联网应用，也会检查未上传记录。
- 只有 InfluxDB 返回 `204 No Content` 后才推进上传游标。已经确认的记录不会在每次联网时重传；失败的批次在下次 STA 重连后重试。
- 单次首页上传窗口最长 5 分钟。记录较多而未传完时，剩余部分留到下一次联网窗口。

## 1. 准备 InfluxDB

推荐使用 InfluxDB 2.x。它可以运行在 Home Assistant 主机、NAS 或局域网服务器上；只要 GOGO 能访问其 IP 和 8086 端口即可。Home Assistant OS 中的第三方 App 不是 Home Assistant 官方集成的一部分，安装前应自行确认来源和备份策略。

在 InfluxDB 中完成以下设置：

1. 创建 Organization，例如 `home`。
2. 创建 Bucket，例如 `gogo`，并按需要设置保留期限；希望长期保存就不要设过短的 retention。
3. 创建一个只对 `gogo` Bucket 有写权限的 API Token，供 GOGO 使用。
4. 如需 Grafana或 HA 查询，再单独创建只读 Token，不要复用设备写入 Token。

固件使用 InfluxDB 官方的 `POST /api/v2/write`、line protocol 和微秒级原始时间戳（`precision=us`）。参考 [InfluxDB 2 写入说明](https://docs.influxdata.com/influxdb/v2/get-started/write/)。

## 2. 配置 GOGO

打开 GOGO Web 管理页，在“BMS 历史上传”填写：

| 设置 | 示例 | 说明 |
|---|---|---|
| 启用 InfluxDB 上传 | 开启 | 关闭时仍在本地记录，只暂停上传 |
| InfluxDB 地址 | `http://192.168.1.10:8086` | 只填根地址，不要附加 `/api/v2/write`；局域网 IP 通常比 mDNS 名称可靠 |
| Organization | `home` | InfluxDB 中的组织名称或 ID |
| Bucket | `gogo` | 已创建的 Bucket |
| 写入 Token | `...` | 只写 Token；页面不会回显，之后留空表示不修改 |

保存后，页面状态会显示本地条数、待传条数、覆盖/损坏/队列丢弃数、上传状态和最近 HTTP 状态码。`204` 表示最近一批写入成功。

如果使用 HTTPS，服务器证书必须能由固件内置的公共 CA bundle 验证；局域网自签名证书当前不会被接受。可信局域网内可直接使用 HTTP。

## 3. 验证数据

在 InfluxDB Data Explorer 中查询：

```flux
from(bucket: "gogo")
  |> range(start: -24h)
  |> filter(fn: (r) => r._measurement == "gogo_bms")
```

数据结构如下：

| InfluxDB 名称 | 含义 | 单位/类型 |
|---|---|---|
| measurement | `gogo_bms` | 固定值 |
| tag `device` | `jk_bms_<规范化保护板MAC>` | 按保护板身份区分；仅无法追溯身份的旧记录沿用旧标签 |
| `voltage_v` | 总电压 | V，浮点 |
| `power_w` | 功率，可为负 | W，整数 |
| `soc_percent` | 电量 SOC | %，整数 |
| `battery_temp_1_c` | 电池温度 1 | °C，浮点 |
| `battery_temp_2_c` | 电池温度 2 | °C，浮点 |
| `mos_temp_c` | MOS 温度 | °C，浮点 |
| `cell_diff_mv` | 最大单体压差 | mV，整数 |

单体电压使用同一 Bucket 中的 `gogo_bms_cells` measurement，字段为 `cell_01_v`、`cell_02_v` 等，单位 V、精度 0.001 V；`device` 与核心数据相同。记录间隔、兼容性和 Grafana 查询见 [单体电压历史说明](bms-cell-history-2026-09-20.md)。

## 4. 在 Home Assistant 中看历史曲线

最合适的方式是 Grafana 直接查询 `gogo` Bucket，再把 Grafana 面板作为 Home Assistant 的“网页”仪表盘嵌入。这样补传的数据会按原采集时间显示，而不是挤在联网时刻。

Grafana 的 InfluxDB 数据源选择 InfluxDB 2.x/Flux，并填写 URL、Organization、默认 Bucket `gogo` 和只读 Token。官方字段说明见 [Grafana InfluxDB 数据源配置](https://grafana.com/docs/grafana/latest/datasources/influxdb/configure/)。面板可使用：

```flux
from(bucket: "gogo")
  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)
  |> filter(fn: (r) => r._measurement == "gogo_bms")
  |> filter(fn: (r) => contains(value: r._field, set: [
    "voltage_v", "power_w", "soc_percent", "battery_temp_1_c",
    "battery_temp_2_c", "mos_temp_c", "cell_diff_mv"
  ]))
```

建议把不同量纲拆为三张图：电压/压差、功率/SOC、三个温度。Home Assistant 可在“设置 → 仪表盘”中新建 Webpage dashboard 或添加网页卡；网页能否嵌入还取决于 Grafana 的登录、HTTPS 和 iframe 安全设置。参考 [Home Assistant Webpage dashboard](https://www.home-assistant.io/dashboards/dashboards/)。

## 5. 可选：在 HA 中创建最新值实体

如果还想在 HA 卡片中显示“最近一次电压/SOC”，可添加官方 InfluxDB 集成并从这个外部 Bucket 创建 Flux 查询传感器。官方集成与 HA Recorder 并行，不能把补传的旧点自动还原成 HA 原生 History；历史趋势仍应以 InfluxDB/Grafana 为准。参考 [Home Assistant InfluxDB 集成](https://www.home-assistant.io/integrations/influxdb/)。

下面是电压实体示例，其他字段复制后修改 `name`、`unit_of_measurement` 和 `_field`：

```yaml
sensor:
  - platform: influxdb
    api_version: 2
    host: 192.168.1.10
    port: 8086
    ssl: false
    token: !secret gogo_influx_read_token
    organization: YOUR_ORGANIZATION_ID
    bucket: gogo
    queries_flux:
      - name: GOGO BMS Voltage
        unique_id: gogo_bms_voltage
        unit_of_measurement: V
        range_start: "-30d"
        query: >
          filter(fn: (r) => r._measurement == "gogo_bms" and
            r._field == "voltage_v")
          |> sort(columns: ["_time"], desc: true)
```

修改 YAML 后先在 Home Assistant 中执行配置检查再重启。若通过 UI 添加 InfluxDB 集成，URL、Organization、Bucket 和只读 Token与上面保持一致即可。
