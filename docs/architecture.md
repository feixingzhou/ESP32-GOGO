# 架构与应用扩展

ESP32 GOGO 以原生 ESP-IDF 组件为边界。`main` 负责启动顺序、服务编排与应用注册；各组件不直接依赖 Arduino API。

## 分层

```text
应用页面 / App 行为
        ↓
app_core（切换、共享 AppSnapshot、生命周期）
        ↓
业务服务（BMS、GPS、天气、NAS、相册、设置）
        ↓
平台服务（UI、显示、网络、存储、Web、按键、电源）
        ↓
ESP-IDF（NimBLE、esp_wifi、esp_http_server、esp_lcd、NVS、LittleFS）
```

## 添加应用的约定

1. 为新功能建立独立 `components/<app_name>` 组件，不把协议或解析逻辑放进 `main`。
2. 在 `app_core` 的 App Shell 中注册名称、图标和入口。
3. 跨任务状态写入 `AppSnapshot`，由 UI 按 revision 刷新；不要从网络或 BLE 回调直接操作 LVGL。
4. 复用 `components/ui` 的主题、字体和图形控件，避免重复加载图标字体或大位图。
5. 配置项加入 `Settings` 后，同时实现 NVS 的加载、保存和版本迁移。

## NAS 采集协议

NAS 页面使用带 HTTP Basic Authentication 的 WSS 端点。协议版本由 JSON 字段 `v` 标识，当前为 `v=1`。开发板仅在 NAS 应用打开时连接；它每 60 秒发送一次心跳，采集端每秒推送样本，并在最后一个客户端断开或 120 秒未收到心跳后停止采样。
