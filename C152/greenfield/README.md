# C152 Greenfield 固件

这是 C152 独立重写的新固件目录。它不依赖 `impl/`、`impl_v3/` 或旧尝试的源码；旧文件保持原样。

## 当前实现

- 黄色 A 键按住采集、松开停止；15 秒自动上限。
- 固定为 16 kHz、单声道、16-bit PCM，最多 480,000 字节；缓冲从 PSRAM 分配。
- 屏幕显示聆听、采集完成、播放、停止或错误状态；麦克风只在 A 键按住时启用。
- B 键在本地回放刚才录下的片段，再按 B 可立即停止。这是验证设备录放硬件的本地监听路径，不是 Hermes 回复。
- 触摸坐标与轻触状态保留在屏幕下方。

## 端到端对讲状态

**尚未连接 Hermes 在线语音对话。** Issue #10 的只读后端核查报告指出当前服务仅提供文本 `/v1/chat/completions`，没有设备可调用的音频上传/合成路由。源码没有包含 Wi-Fi 密码、设备令牌或假设中的服务 URL，也不会把录音自动发送。

后端路由确认后，设备适配需要使用 HTTPS、可撤销的设备凭据，并约定整段音频上传、回复文本和播放音频格式；本固件暂时只落实并暴露本地 PCM 捕获/播放路径。录音数据在下一次按键采集时覆盖，当前会话结束或掉电后不保存。

这是后续数字生命动画、按键语音对话和 Hermes 联动的底层基础。当前还没有语音、网络连接、宠物动画或正式产品 UI。

## 官方硬件依据

M5Stack 官方将 StopWatch 标为 SKU C152，主控 ESP32-S3R8，466×466 AMOLED 触屏，按键 A/B，触摸控制器由板载版本决定。官方页面也记录了 v1.0 / v1.0.1 的接口标贴差异；设备标贴版本需在真机验收时核对，不能据此接线推测。

官方 PlatformIO 示例使用 `board = esp32s3box`、Arduino framework、16 MB 分区及 QIO/OPI 内存配置，本项目先按该公开配置起步。

- 硬件与官方软件资料：https://docs.m5stack.com/en/core/StopWatch
- M5Unified 触摸 API 示例：https://github.com/m5stack/M5Unified/tree/0.3.1/examples/Basic/Touch/DragDrop
- M5Unified 麦克风录音 API 示例：https://github.com/m5stack/M5Unified/blob/0.3.1/examples/Basic/Microphone/Microphone.ino
- M5Unified 0.3.1、M5GFX 0.3.1、M5PM1 1.0.7、M5IOE1 1.0.9 作为依赖版本固定在 `platformio.ini`。

## 本地构建

需要安装 PlatformIO Core 或 VS Code PlatformIO 扩展：

```sh
cd C152/greenfield
pio run -e m5stack-stopwatch
```

最近一次最终构建（2026-11-30）：PlatformIO Core 6.2.0，环境 `m5stack-stopwatch`，退出码 0；固件 575,888 字节，SHA-256 `9a4988d0f713bf131f12d284a5d956afc9ca69d05819c282a9d7cfa3b732c044`。产物位于 `.pio/build/m5stack-stopwatch/firmware.bin`。

烧录、串口监视和录放真机验收尚未执行。**编译通过不代表设备端录放已验证。**

## 当前证据状态

- 代码已写入独立分支并提交。
- **尚未编译、尚未烧录、尚未真机验证。**
- 真机验收时需确认触点坐标随手指移动、四方向滑动和轻点能被正确识别，A/B 按键能更新状态并在串口输出事件。
- 编译若失败，先修复此交互底座并记录实际日志，再进入语音链路。
