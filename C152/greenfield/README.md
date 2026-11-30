# C152 Greenfield 固件

这是 C152 独立重写的新固件目录。它不依赖 `impl/`、`impl_v3/` 或旧尝试的源码；旧文件保持原样。

## 第一个可见目标

本版只验证设备基础输入输出：

- 初始化 StopWatch 显示屏并显示交互页面。
- 触摸时显示实时坐标，释放时识别点击/上下左右滑动。
- A、B 两个可编程按键分别给出屏幕和串口反馈。
- 串口日志固定为 115200 baud。

这是后续数字生命动画、按键语音对话和 Hermes 联动的底层基础。当前还没有语音、网络连接、宠物动画或正式产品 UI。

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

烧录及串口监视需要所有者明确安排设备验收窗口；本任务未执行这些操作。

## 当前证据状态

- 代码已写入独立分支并提交。
- **尚未编译、尚未烧录、尚未真机验证。**
- 真机验收时需确认触点坐标随手指移动、四方向滑动和轻点能被正确识别，A/B 按键能更新状态并在串口输出事件。
- 编译若失败，先修复此交互底座并记录实际日志，再进入语音链路。
