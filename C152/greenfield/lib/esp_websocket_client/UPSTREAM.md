# 上游来源

- 组件：Espressif `esp_websocket_client`
- 版本：1.8.0（`websocket-v1.8.0`）
- 上游仓库：<https://github.com/espressif/esp-protocols>
- 上游提交：`70bf122fc8bc74622dcf7e15233b5b2af9088df5`
- 许可：Apache-2.0，见同目录 `LICENSE`

只包含客户端 C 源码与公开头文件。ESP-IDF 的 TLS、TCP transport、HTTP parser、event、timer 和 lwIP 依赖由 PlatformIO Arduino 3.3.12 的 ESP32-S3 SDK 包提供；其 include 路径在工程 `platformio.ini` 中相对 `${platformio.packages_dir}` 配置，不绑定某台开发机路径。
