# 眼睛动画性能指标（FACE_INIT / FACE_PERF）

行号指 commit `0506636` 的 `C152/greenfield/src/`。设备日志里这两行以 `DEVLOG(...)` 输出（走 `devlog.cpp`，上传后在服务器 obs 里是 `ev=dev`）。

## FACE_PERF（每 10 秒一行）

```
FACE_PERF fps=<n> render_us=<n> push_us=<n> half=<0|1>
```

输出：`main.cpp:352-361` `log_face_perf()`，在 `loop()` 里每圈调用（`main.cpp:1495`）。
累计变量 `perf_frames / perf_render_us / perf_push_us / perf_since_ms` 在 `main.cpp:309`；每画完一帧在 `draw_voice_character()` 末尾累加（`main.cpp:598-612`）。
窗口 ≥ 10000 ms 且 `perf_frames > 0` 才输出，输出后清零重新累计（`main.cpp:354, 359-360`）。
全部是整数除法，向下取整；只有语音页（`Page::Voice`）画脸才计数，别的页面不计，所以不在语音页时不会有 FACE_PERF。

| 字段 | 含义 | 计算 |
|---|---|---|
| `fps` | 这 10 秒窗口里**实际画出**的帧率（不是上限） | `perf_frames * 1000 / (now - perf_since_ms)`（`main.cpp:356`）。受帧间隔上限约束：空闲 40 ms = 25 fps，听/说 50 ms = 20 fps，PTT 录音 66 ms = 15 fps（`main.cpp:270-272, 1484-1486`）。主循环被 WebSocket/音频占住时会更低 |
| `render_us` | **每帧平均**的 CPU 渲染耗时（微秒）：`face::update()` 全部（恢复上一帧脏矩形 + 语音覆盖层回调 `voiceOverlayFn` + 左右眼 `render_eye`），**不含**往屏幕推送 | `perf_render_us / perf_frames`，其中单帧 = `t1 - t0`，`t0 = micros()`（`main.cpp:598`）在 `face::update` 之前，`t1`（`main.cpp:601`）在之后 |
| `push_us` | **每帧平均**把像素推到屏幕的耗时（微秒）：`startWrite()` … `endWrite()` 之间，整屏 `push_canvas()` 或按脏矩形 `push_clip()`（偶数边界对齐，`main.cpp:90, 341-350`）以及覆盖层各脏矩形 | `perf_push_us / perf_frames`，单帧 = `micros() - t1`（`main.cpp:602-612`） |
| `half` | **输出那一刻**眼睛是否处于半分辨率（2×2 像素块）渲染：1 = 半分辨率，0 = 全分辨率 | `face::halfRes()` 返回 `g_half`（`face_sdf.cpp:508`），不是窗口平均，只是瞬时状态 |

`half` 的来源（`face_sdf.cpp`）：
- 自动模式（`g_force_half = -1`）：`face::update()` 末尾对单帧渲染耗时做指数平均 `g_avg_us = (g_avg_us*7 + g_render_us)/8`（`face_sdf.cpp:639-640`；
  `g_render_us` 的起点是 `face_sdf.cpp:615` 的 `t0`，终点 `:639`）。`g_avg_us > kHalfResAboveUs (18000 µs)` 切到半分辨率；
  已在半分辨率且 `g_avg_us * 4 < kFullResBelowUs (9000 µs)` 切回全分辨率（`face_sdf.cpp:641-644`，阈值在 `face_params.h:77-79`，滞回）。
- 强制：PTT 录音（`mic_started && !DuplexAudio.ready()`）时 `main.cpp:1483` 调 `face::forceHalfRes(1)`，其它时候 `-1` 恢复自动；
  `face_sdf.cpp:634` 取 `g_force_half >= 0 ? g_force_half == 1 : g_half`。
- 半分辨率时每个采样写 2×2 块（`render_eye`，`face_sdf.cpp:289-325`），渲染代价大约降到 1/4，所以回切判据用 `g_avg_us * 4`。
- 注意 `half=1` 时 `render_us` 是半分辨率的耗时，不能和全分辨率直接比较；对比前先固定 `forceHalfRes(0/1)`。

局部重绘（脏矩形）：`face::update()` 返回 `dirty`（上一帧眼睛包围盒 ∪ 这一帧包围盒，`face_sdf.cpp:621-633`）与 `full`（整屏重绘标志，换页/失效时为真）。
非整屏时只推 `dirty` 与覆盖层矩形（`main.cpp:603-608`）。要测局部重绘的收益，就是比较 `push_us` 与 `render_us` 的变化。

## FACE_INIT（启动时一行）

```
FACE_INIT ok=<0|1> light=<0|1> why=<str> psram_free=<bytes> largest=<bytes>
```

输出：`main.cpp:1117-1120`（`setup()`，在创建 480×480 RGB565 PSRAM 画布之后）。

| 字段 | 含义 |
|---|---|
| `ok` | `face_ready`：画布创建成功（`canvas_ok`，`main.cpp:1112`）并且 `face::begin(&character_canvas)` 成功（`main.cpp:1114`）。0 时走备用画面，不会黑屏 |
| `light` | 语音光效（`ui::voiceLightBegin()`）是否初始化成功；可选，失败时脸照常运行 |
| `why` | 失败原因：`face::initError()`（`face_sdf.cpp:451`，如 `canvas_null` / `canvas_size_WxH` / `canvas_depth_N` / `canvas_buffer_null` …），画布分配失败时为 `canvas_alloc_failed`；成功时为空串 |
| `psram_free` / `largest` | 这一刻 PSRAM 剩余总量 / 最大连续块（字节），`heap_caps_get_free_size/largest_free_block(MALLOC_CAP_SPIRAM)` |

同一启动阶段还有：`DISPLAY w=.. h=.. rot=.. depth=.. canvas=480x480 off=ox,oy`（`main.cpp:1100-1104`，实机应为 468×468、偏移 -6,-6）、
`PSRAM_BEFORE_CANVAS`、`CANVAS ok=..`（`main.cpp:1106-1111`）、`C152_BOOT boot=<id> fw=<编译时间>`（`main.cpp:1081`）、
`C152_RESET reason=<esp_reset_reason> prev_up_s=<上次运行秒数>`（`main.cpp:1085`），用来查自动重启原因。
另外心跳 `HB`（`devlog` / `bridge_client.cpp`）带 heap/psram 数据。

## 与链接器内存报告对照

`memory-report.txt`：内部 RAM 91,556 / 327,680 字节（27.9%，静态占用，不含运行期堆与 PSRAM 画布）；Flash 2,081,787 / 6,553,600（31.8%，按 app 分区 0x640000 计）。
480×480×2 = 460,800 字节的脸画布与同样大小的背景缓冲在 PSRAM（`character_canvas.setPsram(true)`，`main.cpp:1096`；背景缓冲 `g_bg` 也优先分配在 PSRAM，`face_sdf.cpp:474`），不在上面的 RAM 里。
