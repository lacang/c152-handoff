# C152 Greenfield 固件

这是 C152 独立重写的新固件目录。它不依赖 `impl/`、`impl_v3/` 或旧尝试的源码；旧文件保持原样。

## 当前实现

- 黄色 A 键按住采集、松开结束轮次；音频按 40 ms / 640 sample 的 PCM16 帧流式上传，不在设备端积累整段录音，因此不受 PSRAM 录音容量或应用层 15 秒限制。
- 播放期间按 A 会先本地静音、取消旧轮次，再启动新录音；B 键停止并取消当前回复。
- 输入为 16 kHz、单声道、PCM16；上传队列固定为 16 帧，用于短时网络抖动。队列溢出时明确中断并显示错误，不静默丢音。
- 收到的 TTS 以 40 ms 帧排队播放；旧 turn 的下行帧会按 turn id 和序号过滤。
- 麦克风只在按住 A 时启用；联网失败会显示离线状态，不缓存、不补发录音。
- 屏幕显示 Bridge 连接、聆听、等待、播报、停止和错误状态。转写正文不写入串口日志。

## Bridge 本地配置

`src/bridge_config.h` 只包含部署主机和 CA 证书，不包含 Wi-Fi 密码或设备 token。首次启动时通过 USB 串口逐行输入 `wifi.ssid=...`、`wifi.password=...`、`device.token=...`，固件把这些值保存到 NVS；设备 token 不会编进固件镜像，也不会被固件打印到串口。请在串口终端关闭本地输入回显后再输入密码和 token。未配置有效 WSS 主机/CA 或 NVS 凭据时，设备显示 setup/offline 且不会启动麦克风。

Bridge 服务端和腾讯 ASR/TTS adapter 源码已新增到 `../bridge/`，但没有供应商凭据/在线调用证据，Hermes 也尚未部署此服务；所以设备现在仍不能完成在线对话。TLS 采用 CA 校验；CA bundle 应来自部署所用 HTTPS 主机的可信证书链。
- 触摸坐标与轻触状态保留在屏幕下方。

## 端到端对讲状态

设备侧 WSS 客户端已构建；服务端 Bridge 和腾讯 ASR/TTS adapter 源码已写入本地工作树。当前 GitHub 任务 #12 仍标记 blocked，但这份本地源码尚未提交到 GitHub，也尚未做真实 provider 调用。源码不包含 Wi-Fi 密码或设备令牌，真实服务 URL 仍待部署后配置。

正式链路按 `C152 → WSS → 自建 Bridge → 流式 ASR → Hermes → 流式 TTS → C152` 落地。设备/服务端帧格式、轮次取消、鉴权与部署/回滚见 [语音桥接 API 协议 v1](../语音桥接_API_协议_v1.md)。按键模式与用户主动启用的常开聆听共用一条会话链路；设备按键/本地 VAD 可立即停播、取消旧轮次并抢占录音。凭据仅在服务端保存，设备仅使用可撤销设备凭据。动作和场景的自动触发、手动切换、仲裁及回退规则见 [架构_交互与动作触发.md](../架构_交互与动作触发.md) 和 [scene_triggers.json](../scene_triggers.json)。

常开聆听默认关闭；开启后要有持续麦克风指示，VAD 负责静音门控，用户一键关麦。首版实现目标为半双工轮流交互和抢占式打断，不承诺全双工回声消除。

这是后续数字生命动画、按键语音对话和 Hermes 联动的底层基础。连续聆听/VAD、异步工作状态回传和宠物动画仍待实现。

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

最近一次构建（2026-12-01）：PlatformIO Core，环境 `m5stack-stopwatch`，退出码 0；当前设备端 PTT/WSS 客户端固件 599,440 字节，SHA-256 `0b0446beeb70a6b5753da77979305b3954397ac1638bbe3e2504a9c9ce0ce83f`。产物位于 `.pio/build/m5stack-stopwatch/firmware.bin`。这只是编译通过，仍未烧录/真机验收；Bridge 主机与 CA、供应商密钥及 Hermes endpoint 均未配置。

烧录、串口监视和录放真机验收尚未执行。**编译通过不代表设备端录放已验证。**

## 当前证据状态

- 原 PTT 本地录放基线已在独立分支提交；当前 WSS/流式录放改动尚未提交。
- 最新设备端联网改动已完成一次 PlatformIO 构建；尚未烧录、尚未真机验证。
- 服务端 Bridge 和腾讯 ASR/TTS adapter 源码已新增在 `../bridge/`，尚未提交；需配置服务凭据和语音音色，随后才能启动并做真实在线验收。
- 真机验收时需确认触点坐标随手指移动、四方向滑动和轻点能被正确识别，A/B 按键能更新状态并在串口输出事件。
- 连续聆听/VAD、后台任务进度和动作状态联动尚未实现，不能据本次编译标记为产品完成。
