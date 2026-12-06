# C152 眼睛 SDL 模拟器

此目录直接编译固件中的 `src/face/face_sdf.cpp`，以 480×480 RGB565 画布每 5 秒自动切换一种眼睛状态，并打印算法帧率和渲染 P50/P95。窗口性能只代表当前 Mac 的算法/画布耗时，不代表 ESP32-S3 帧率、电量或真实屏幕传输；触摸、按键去抖、I2S/AEC、WSS、震动及固件主循环均不在此模拟器内。

```sh
cd C152/greenfield/simulator_sdl
pio run -e native
pio run -e native -t upload
```
