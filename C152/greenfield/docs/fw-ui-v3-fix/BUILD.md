# 构建说明（c152-ui-v3-fix.bin）

固件：C152 / `C152/greenfield`，PlatformIO 环境 `m5stack-stopwatch`，目标 ESP32-S3（M5Stack StopWatch）。
对应提交：`0506636`（本分支 `c152-ui-v3-fix-src-20261204` 的第一个文档提交之前的源码，源码未做任何改动，本分支只新增 `docs/fw-ui-v3-fix/`）。

## 工具链（实际用于出这份固件的版本）

| 项 | 版本 |
|---|---|
| PlatformIO Core | 6.2.0（`pio --version`） |
| Python（跑 pio 的） | 3.13.5 |
| platform | `espressif32@8.0.0`（`platformio.ini` 里写死） |
| framework | `framework-arduinoespressif32 @ 4.30312.261116`（Arduino-ESP32 3.3.12） |
| 预编译 SDK | `framework-arduinoespressif32-esp32s3-libs @ 3.3.12`（ESP-IDF v5.5.5） |
| 编译器 | `toolchain-xtensa-esp-elf @ 14.2.0+20260121`（`xtensa-esp-elf-gcc (crosstool-NG esp-14.2.0_20260121) 14.2.0`） |
| esptool（打包镜像） | `tool-esptool @ 2.50400.0`（esptool v5.4.0），`elf2image --flash-mode dio --flash-freq 80m --flash-size 16MB --elf-sha256-offset 0xb0` |
| board | `esp32s3box`，`board_build.arduino.memory_type = qio_opi`，16 MB Flash，PSRAM |
| 分区表 | `default_16MB.csv`（框架自带，sha256 `8eab8dda…2ed`）：app0 `ota_0` @ 0x10000 大小 0x640000 |

库（`lib_deps` 精确版本，实际解析结果取自 `.pio/libdeps/m5stack-stopwatch/*/library.json`）：

| 库 | 版本 |
|---|---|
| m5stack/M5Unified | 0.3.1 |
| m5stack/M5GFX | 0.3.1 |
| m5stack/M5PM1 | 1.0.7 |
| m5stack/M5IOE1 | 1.0.9 |
| bblanchon/ArduinoJson | 7.3.1 |

仓库内自带（`lib/`，不用下载）：`esp_sr_aec`（预编译 AEC 静态库）、`esp_websocket_client` 1.8.0。
眼睛脸的全部源码都在 `src/`，没有外部依赖，也没有生成文件：`src/face/face.h`、`src/face/face_params.h`、`src/face/face_sdf.cpp`；
UI 与字体：`src/ui/ui_kit.{h,cpp}`、`src/ui/fonts/*.h`（已提交的预生成字体头文件，生成脚本 `tools/make_vlw.py`）；
嵌入素材（`board_build.embed_files`）：`assets/{chat,access_alarm,equalizer,settings}.png`。
`.gitignore` 只排除 `.pio/` 与 `.platformio/`，上述文件都已被 git 跟踪。

## 构建命令

普通机器（只装了 espressif32@8.0.0）：

```bash
cd C152/greenfield
pio run -e m5stack-stopwatch
# 产物 .pio/build/m5stack-stopwatch/firmware.bin  → 只写 0x10000
```

如果机器上同时装过 espressif32@9.0.0，`platformio.ini` 里不带版本号的 `-I.../framework-arduinoespressif32-esp32s3-libs/include/...`
会解析到 4.0.0 的 lwIP 头文件，编译报 `redefinition of 'int accept(...)'`。这时用本目录的
`platformio.pinned.ini`（只是把 `-I` 路径钉到 `...-libs@3.3.12`，其它内容和 `platformio.ini` 完全一样）：

```bash
cd C152/greenfield
pio run -c docs/fw-ui-v3-fix/platformio.pinned.ini -e m5stack-stopwatch
```

## 逐字节复现（已验证）

`docs/fw-ui-v3-fix/repro-build.sh` 一键复现，**结果与手表上刷入的固件逐字节相同**：
`sha256 a3ab5e0b636f5cc575c9b39bd859e312fdd5546ccd83b6f936546d72cf1b713c`，2,115,920 字节。要点：

1. 源码里有 `__DATE__ __TIME__`（`main.cpp:1081` 的 `C152_BOOT fw=`、`bridge_client.cpp:617` 的 hello `fw`），框架的
   `chip-debug-report.cpp` 也有。原始构建是增量构建，三个目标文件的编译时间不同（UTC：bridge_client 14:49:47，
   chip-debug-report 14:49:57，main 15:04:16）。GCC 认 `SOURCE_DATE_EPOCH`，脚本分三步让每个文件用原来的时间戳。
2. 应用描述符里的 ELF SHA-256（镜像偏移 0xB0）受源码绝对路径影响（调试信息）。原始构建的路径是
   `/workspace/c152-handoff/C152/greenfield`。换路径编译，代码完全一样，但只有 65 个字节不同（32 字节 ELF 哈希 + 33 字节尾部
   校验和与校验哈希），整体 sha256 会变。脚本默认用原路径；其它路径可以用 `unshare -Urm` 之类把目录绑定到原路径。
3. 实测：在 `/workspace/c152-rebuild`（不同路径）构建得到 `af462035…3ba8`，大小相同、仅上述 65 字节不同；
   在原路径（bind mount）构建得到 `a3ab5e0b…713c`，完全一致。

## 构建日志与内存报告

- `build-log-1-full-compile.txt`：全量编译（`pio run -v`），含所有编译命令与警告。
- `build-log-2-bridge_client-relink.txt`、`build-log-3-main-relink-final.txt`：两次增量重编，后者是最终链接与打包。
- `memory-report.txt`：`RAM: 27.9% (91556/327680)`、`Flash: 31.8% (2081787/6553600)`，`size` 输出、`esptool image-info` 全文、最大符号。
- `firmware.map.gz`：完整链接 map（gzip，解压后约 18 MB）。
- 注意：pio 的 `Flash 31.8%` 分母是 6553600（app 分区 0x640000），不是 16 MB。
