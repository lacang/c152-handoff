# 固件 ↔ 源码对应关系

| 项 | 值 |
|---|---|
| 固件文件 | `c152-ui-v3-fix.bin`（= `.pio/build/m5stack-stopwatch/firmware.bin`） |
| SHA-256 | `a3ab5e0b636f5cc575c9b39bd859e312fdd5546ccd83b6f936546d72cf1b713c` |
| 大小 | 2,115,920 字节（0x204950） |
| 源码提交 | `0506636`  “C152 UI v3 fix: black screen on hardware (468x468 panel), fallback screen, reset diagnostics” |
| 提交链 | `981cd50` UI v3 → `f51b95a` 名字（豆包 / Hermes / DeepSeek Harness / Codex）→ `0506636` 黑屏修复 |
| 工作区状态 | 构建时工作区没有未提交改动：构建所用文件与 `0506636` 一致；本分支另行用干净克隆在同一提交上重编，得到相同 sha256 |
| 镜像构建时间 | main.cpp：Dec  4 2026 15:04:16 UTC（= 2026-12-04 23:04:16 北京时间），日志里的 `C152_BOOT fw=` 就是这个字符串 |
| 刷写偏移 | `0x10000`（`app0`/`ota_0`），**只写应用镜像**，不动 0x0 引导、0x8000 分区表、NVS（Wi-Fi 与设备令牌保存在 NVS，不会丢） |
| 分区表 | `default_16MB.csv`：nvs 0x9000、otadata 0xe000、app0 0x10000(0x640000)、app1 0x650000、spiffs 0xc90000、coredump 0xFF0000 |
| 刷机命令 | `esptool.py --chip esp32s3 --port <串口> --baud 921600 write_flash 0x10000 c152-ui-v3-fix.bin` |
| 同次构建的 bootloader / 分区表 | 见 `SHA256SUMS`（本次没有写这两个） |
| 逐字节复现 | 已验证，见 `BUILD.md`、`repro-build.sh` |

`0506636` 相对上一版（`f51b95a`）的改动：去掉对 480×480 屏幕的严格尺寸检查，按实际屏幕（468×468，偏移 -6,-6）居中；
脸启动失败时画备用画面（`draw_fallback_screen`，`main.cpp:493`）；启动时记录重启原因（`C152_RESET`，`main.cpp:1085`）。

固件本体（.bin）没有提交进仓库，只提交校验码；二进制在服务器 `/home/ag/c152-ui-v3-fix.bin` 和 `c152-handoff-notes/ui-v3-fix/bin/`。
