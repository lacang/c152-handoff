# 上游来源

- 组件：Espressif ESP-SR
- 组件版本：2.6.2
- 上游仓库：<https://github.com/espressif/esp-sr>
- 上游提交：`bb552f1a559396a17681299cb3e199a0f1a4520a`
- 许可：Apache-2.0，见同目录 `LICENSE`
- 芯片目标：ESP32-S3

本目录仅保留全双工 AEC 所需的公开头文件和 `libesp_audio_processor.a`，没有引入唤醒词、语音识别模型或其他 ESP-SR 模型包。二进制归档是 Espressif 为 ESP32-S3 发布的预编译库，不是本项目自行实现的 DSP 算法。
