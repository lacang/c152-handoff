# C152 Greenfield 固件

这是 C152 独立重写的新固件目录。它不依赖 `impl/`、`impl_v3/` 或旧尝试的源码；旧文件保持原样。

## 当前可见内容

- StopWatch 屏幕初始化与基础交互页面。
- 触摸时显示实时坐标，释放时识别点击和上下左右滑动。
- A、B 两个可编程按键提供屏幕及串口反馈。
- 本地胖鱼待机动画：游动、呼吸、眨眼、尾鳍摆动和气泡。动画不使用网络或模型调用。
- 串口日志固定为 115200 baud。

这是后续按键语音对话、Hermes 状态联动的底层基础。当前没有语音或网络功能，数字鱼也仍是基础图形原型，尚无正式美术资源。

## 官方硬件依据

M5Stack 官方将 StopWatch 标为 SKU C152，主控 ESP32-S3R8，466×466 AMOLED 触屏，按键 A/B，触摸控制器由板载版本决定。官方页面也记录了 v1.0 / v1.0.1 的接口标贴差异；设备标贴版本需在真机验收时核对，不能据此接线推测。

官方 PlatformIO 示例使用 `board = esp32s3box`、Arduino framework、16 MB 分区及 QIO/OPI 内存配置，本项目先按该公开配置起步。

- 硬件与官方软件资料：https://docs.m5stack.com/en/core/StopWatch
- M5Unified 触摸 API 示例：https://github.com/m5stack/M5Unified/tree/0.3.1/examples/Basic/Touch/DragDrop
- M5Unified 0.3.1、M5GFX 0.3.1、M5PM1 1.0.7、M5IOE1 1.0.9 作为依赖版本固定在 `platformio.ini`。

## 本地构建

需要安装 PlatformIO Core 或 VS Code PlatformIO 扩展：

```sh
cd C152/greenfield
pio run -e m5stack-stopwatch
```

此分支尚未编译、刷写或真机验证。

## 验收标准

- 屏幕能稳定显示圆屏页面和本地鱼动画。
- 触摸时坐标随手指移动；轻点和四方向滑动识别正确。
- A/B 按键能更新状态并输出串口事件。
- 不宣称编译成功等于真机可用；构建日志、固件哈希与真机结果分别记录。
