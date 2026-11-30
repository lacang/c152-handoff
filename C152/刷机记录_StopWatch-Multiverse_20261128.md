---
permalink: vault/09-projects/c152-秒表对讲机/刷机记录-stop-watch-multiverse-20261128
title: 刷机记录_StopWatch-Multiverse_20261128
type: note
---

# C152 刷机记录：StopWatch Multiverse

时间：2026-11-28 21:15 CST
设备：M5Stack StopWatch C152，ESP32-S3，16MB Flash，8MB PSRAM，MAC `cc:68:c7:8b:ec:74`
固件：StopWatch Multiverse（sindney/m5stack_toys，四个 app：秒表、平衡仪、徽章、U 盘）

## 结论
已刷入并启动。四分区写入全部 `Hash of data verified`，`Hard resetting via RTS pin` 执行完成。设备端口由下载模式的 `/dev/cu.usbmodem14201` 变为 app CDC 模式的 `/dev/cu.usbmodemCC68C78BEC742`（端口名即 MAC），确认新固件以 `CDCOnBoot=cdc` 正常枚举。四个 app 的实际交互需人在真机上确认。

## 刷机方式
容器够不到 Mac 的 USB，流程是：容器内 arduino-cli 编译 → scp bin 到 Mac → Mac 上 esptool 分区写入。

分区地址（标准 ESP32-S3，default_16MB 布局）：
- `0x0` bootloader（19984 B）
- `0x8000` 分区表（3072 B）
- `0xe000` boot_app0（8192 B）
- `0x10000` app（728576 B）

命令：
```
/Users/xuanbo/Library/Python/3.9/bin/esptool.py --chip esp32s3 \
  --port /dev/cu.usbmodem14201 --baud 460800 \
  --before default_reset --after hard_reset write_flash \
  0x0 stopwatch_multiverse.ino.bootloader.bin \
  0x8000 stopwatch_multiverse.ino.partitions.bin \
  0xe000 boot_app0.bin \
  0x10000 stopwatch_multiverse.ino.bin
```
产物目录：`/opt/data/cache/scratch/c152_build/`；Mac 暂存 `/tmp/c152_flash/`。未用 16MB 整片 merged.bin，改用分区写入（只写 760KB 有效数据，规避读回 CRC 问题）。

## 备份缺口（未解决，需记住）
刷机前尝试整片/前 4MB 备份均失败：
- stub 模式：`Corrupt data, expected 0x1000 bytes but received 0xfcf/0xec3/0xf31 bytes`
- `--no-stub` 115200 模式：读到 50%（0x200000）后 `Failed to read flash block (result was 01090000: CRC or checksum was invalid)`

判定为 ESP32-S3 USB Serial/JTAG 链路长距离读 flash 的硬伤，降速/分段/无 stub 都无效。没有读到有效整片 bin。

回滚底：官方小智 v2.6.0 合并镜像 `/opt/data/firmware/xiaozhi-stopwatch-v2.6.0/merged-binary.bin`（11374509 B，sha256 前缀 `eeef93…`，已校验），用 M5Burner 或 esptool 整片写回。注意这是官方合并格式、非本次分区布局，回滚等价于回到出厂小智固件。

## 验证状态
- ✅ 编译成功，产物齐全
- ✅ 四分区写入+哈希校验通过
- ✅ 设备重启并以 app CDC 模式重新枚举
- ⬜ 屏幕点亮、四个 app 图标出现（需真机看）
- ⬜ 按键/触摸切换 app 可用（需真机操作）
- ⬜ 秒表计时、平衡仪 IMU、徽章、U 盘逐个可用（需真机操作）

启动横幅 `=== stopwatch_multiverse ===` 在 sketch setup 里只打印一次；app 的 CDC 口无法远程复位，抓日志时横幅已过、读到 0 字节，故未留存日志文本。端口枚举变化是启动的直接证据。

## 回滚
要退回小智：M5Burner 选 v2.6.0，或 esptool 整片写 `merged-binary.bin`（从 0x0）。用户明确不喜欢小智，此路仅作应急回滚底。