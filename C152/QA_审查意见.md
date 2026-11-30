---
permalink: vault/09-projects/c152-秒表对讲机/qa-审查意见
title: QA_审查意见
type: note
---

# C152 一期「研究→设计→研发」独立审查意见

审查角色：独立 QA ｜ 日期：2026-11-28 ｜ 方式：全部材料自己打开读、脚本自己重跑、源码独立拉取核对，不以研发自述为结论依据。

## 1. 结论

**PASS** —— 四样交付齐全且可核（实施清单前后代码对照逐字属实、两个脚本真实跑通且我复跑输出逐字一致、回滚步骤具体到命令、自测报告如实声明边界），研究/设计/实施的关键源码主张经我独立核对全部成立，未验证项均如实标注、没有被当成事实写进实施步骤。

## 2. J1–J6 逐项核查表

### J1 研究结论是否有来源支撑 —— 有，抽查 16 条全部成立

核对方式：独立拉取固件源码（git clone 78/xiaozhi-esp32，HEAD=`4de00aed740595a8713b01f8332b9b2cf30685bc`，与 GitHub API 返回的 v2.6.0 tag 完全一致）与服务端源码（raw.githubusercontent 按 commit `242a7019` 拉取 7 个文件，并与研发的 /tmp/c152src/srv 副本逐文件 diff，全部一致）；另用 GitHub API 抽查社区断言。

| # | 研究结论 | 我的核对依据 | 结果 |
|---|---|---|---|
| 1 | 回答文字走 `tts/sentence_start.text` → `SetChatMessage("assistant")`（application.cc:658-692） | 实测 678-692 行 sentence_start 分支 → `display->SetChatMessage("assistant", text)` | 成立 |
| 2 | 默认单行横滚、多行需开 `CONFIG_USE_MULTILINE_CHAT_MESSAGE`（Kconfig:947-985、lcd_display.cc:1030/1044-1084） | Kconfig:976 `default n`；lcd_display.cc 1030 行 `#if`，1067-1084 单行 `LV_LABEL_LONG_SCROLL_CIRCULAR`；全仓 sdkconfig.defaults 未开此开关 | 成立 |
| 3 | C152 板级有圆屏布局覆盖（m5stack_stopwatch.cc:57-76） | `RoundLcdDisplay::SetupUI()` 抬高 bottom bar、聊天标签宽 `LV_HOR_RES*0.75` | 成立 |
| 4 | 30px 字体（CMakeLists.txt:242-245） | `CONFIG_BOARD_TYPE_M5STACK_STOPWATCH` → `font_noto_sans_basic_30_4` | 成立 |
| 5 | 466×466 圆屏（config.h:32-33；README 4-28） | DISPLAY_WIDTH/HEIGHT=466；README 26-28 CO5300/1.75 寸圆屏；板文件 include `esp_lcd_co5300.h` | 成立 |
| 6 | 触摸：硬件有 CST820B、板级未初始化（config.h:45-46，.cc 零引用） | 全仓 grep：stopwatch 板 `TOUCH_INT_PIN` 只有 config.h 定义、板内 .cc 零使用；README 38-41 写 CST820B@0x15；M5StopWatch-UserDemo 确有 cst820 驱动 | 成立 |
| 7 | 现状只有单击：键1 切对话、键2 调音量（m5stack_stopwatch.cc:236-256） | 实测 238 行 `button1_.OnClick→ToggleChatState()`、248 行 `button2_.OnClick→SetOutputVolume` | 成立 |
| 8 | Button 有 OnPressDown/OnPressUp（button.h:17-18） | 声明在 17-18 行；button.cc:44-68 已实现并注册 `BUTTON_PRESS_DOWN/UP` | 成立 |
| 9 | Application 有 public Start/StopListening（application.cc:814-816） | 实测 814/816 行置事件位；application.h:105/111 声明 | 成立 |
| 10 | ManualStop 模式 + 松手 `SendStopListening`（application.cc:882-933；protocol.h:37-41） | 实测 882-916 启动事件强制 `kListeningModeManualStop`，918-933 停止事件发 `SendStopListening` 回 idle | 成立 |
| 11 | 物理侧键 GPIO 冲突未验证：config.h GPIO2/GPIO1 vs README G1/G2 | 冲突真实：config.h:49-50 vs README:54-55（且拼成 Btuuon）；官方 UserDemo hal_button.cpp:16-17 `USER_BUTTONA_PIN=2 / USER_BUTTONB_PIN=1`，与 config.h 一致 → README 抄错 | 成立（冲突如实上报，设计已交叉验证升 E1） |
| 12 | 上行 Opus/JSON 二进制分帧（websocket_protocol.cc:31-52、108-141） | 实测 31-52 上行 binary type=0、108-141 下行 binary/JSON 分流 | 成立 |
| 13 | 服务端默认 TTS EdgeTTS（config.yaml:249） | 实测第 249 行 `TTS: EdgeTTS`（selected_module 段） | 成立 |
| 14 | 信封：stt → tts start → sentence_start(text) → stop，空音频零二进制帧（sendAudioHandle.py:19-53/282-315/318-346） | 实测 28-41 FIRST→sentence_start、50-51 LAST→stop、128-129 空音频直接 return、344 STT 后自动发 start | 成立 |
| 15 | 固件 Kconfig 无任何 TTS/纯文字开关 | grep TTS/TEXT_ONLY/NO_TTS/DISABLE_TTS/SILENT = 0 命中 | 成立 |
| 16 | v2.6.0 tag=4de00aed；PR #2351-2356 全部未合并 | GitHub API 实测：tag→`4de00aed…` 精确一致；抽查 #2353、#2356 均 `merged=false / state=open` | 成立 |

另核：研究引用的服务端 `connection.py:746-755` TTS 初始化属实（`_initialize_tts` 调 `initialize_tts`，DefaultTTS 兜底）；`default.py:22-23` 兜底仅打印错误——因未拉取该文件，此项「无法核对原文行号」，但不影响结论（服务端无纯文字开关这一主张由 config.yaml 与 create_instance 注册机制独立证实）。

### J2 设计方案是否符合硬件实际 —— 符合，重点三条全部与源码一致

- **466×466 CO5300 圆屏**：config.h:32-33 定义 466×466；板文件 include `esp_lcd_co5300.h` 并带 vendor init 序列；README 26-28 写 CO5300/1.75 寸圆屏。一致。
- **侧键 GPIO2/GPIO1**：config.h:49-50 `BUTTON1_GPIO=GPIO_NUM_2 / BUTTON2_GPIO=GPIO_NUM_1`；官方 UserDemo `USER_BUTTONA_PIN=2 / USER_BUTTONB_PIN=1` 交叉一致。设计把「Button1=GPIO2 是说话键」用于 PTT 改动，与源码绑定一致，行为零歧义。一致。
- **CST820B 触摸未初始化**：stopwatch 板 `.cc` 全文零 touch 引用（TOUCH_INT_PIN 只定义未使用，与其他板如 corep4x/waveshare 在 `.cc` 写 `touch_config.int_gpio_num` 形成对照）。一致。

### J3 不兼容或未经验证的假设 —— 未发现把未验证当事实

研究 §7 列出的 6 条未验证：物理侧键映射、触摸实机可用、S1/S2 运行效果、supermix 可编译、Discussions 全量、TTS 费用延迟。逐一追踪去向：

- 侧键映射、触摸两条：设计用 M5Stack 官方 UserDemo 源码交叉验证，升到 E1（我复核成立），未在实施步骤中当事实使用实体标签。
- S1/S2 运行效果、端到端：实施清单明确不落地改动、自测报告第 2 节显式声明「固件编译没跑/刷机没跑/真实服务端没跑/改动未落地」及原因，未宣称已跑通。
- supermix：设计排除；费用延迟：设计不依赖。

**核心适配器（改动 2）的运行时契约我逐条对着 base.py 验过**：`tts_text_buff`（__init__ 83 行初始化）、`_process_remaining_text_stream`（base.py:639 定义、LAST 时 400 行调用）、`tts_audio_queue`（44 行）、`SentenceType.FIRST` 携带空音频列表（_audio_play_priority_thread 413-464 → sendAudioMessage → send_tts_message(sentence_start) + sendAudio 空参直返）、`LAST` 由工作线程 401-403 自动补 stop、`current_sentence_id` 有 getattr 兜底、线程在 `open_audio_channels`（305-324）无条件启动。适配器覆盖的方法名/签名与基类一致，无假想接口。实施清单改动 4 的「待实测点」（audio_rate_controller 流控延迟）经我核对：纯文字路径 `sendAudio` 空音频直接 return（128-129 行），流控器根本不会被创建，`stop` 处 `_wait_for_audio_completion` 有 hasattr 守卫——最坏也只是晚一点到、不会卡，且已如实标注待实测。**未发现未验证假设被写进实施步骤当事实。** 另核对：设计 §3 情形①②③ 的卡死分析（仅认 start/stop 换状态、文字上屏不查状态、唯一超时是 120s 空闲超时）与 application.cc/protocol.cc 源码一致。

### J4 研发交付是否满足任务要求 —— 四样齐全

| 交付 | 核查结果 |
|---|---|
| 实施清单（含前后代码对照） | 改动 1：改动前代码与我复跑的源码逐字一致（237-245 行 OnClick 块），改动后代码完整可粘贴；改动 2：改动前=文件不存在+链路说明，改动后=新文件全文（类名 TTSProvider）；改动 3：第 249 行与 785-792 行改动前/后 YAML 对照，我实测行号精确。**前后对照不缺** |
| 可跑脚本 | 2 个：`verify_firmware_ptt.py`（对真实源码报未应用 exit=1，对改动后夹具报通过 exit=0）、`verify_server_text_envelope.py`（本地 stub+websocket，exit=0）。我均实际重跑，见 J5 |
| 回滚步骤 | `回滚.md`：改动 1/2/3 逐条具体命令（git checkout 指定 commit / rm 文件 / 刷回基线镜像），含「验证回滚是否到位」的 grep/ls 检查，并声明本轮未演练（诚实） |
| 自测报告 | 有原始输出、有 exit code、有「哪些没跑为什么」4 条显式声明、自评措辞克制（「无设备约束下验证」「验证的是信封格式而非整条 TTS 链路」） |

缺项：无。

### J5 证据缺失 —— 无。两个脚本我都真实重跑，输出与自测报告逐字一致

我自己执行的全部结果（原始输出见第 5 节）：

1. `verify_server_text_envelope.py` → 输出与自测报告 §1.1 **逐字一致**：4 帧按序（stt/start/sentence_start/stop）、二进制帧 0、三项断言全过、`结论: 通过`、exit=0。
2. `verify_firmware_ptt.py` 对真实未改源码（xz32 @ 4de00aed）→ 与自测报告 §1.2 **逐字一致**：`未通过 —— button1_ 仍为 OnClick`、exit=1。
3. `verify_firmware_ptt.py` 对夹具（真实文件复制到 /tmp + 按实施清单改动后代码替换）→ 与自测报告 §1.2 夹具部分 **逐字一致**：OnClick 无残留、OnPressDown/OnPressUp/Start/StopListening 全是、exit=0。

无不一致。诚实说明脚本性质：`verify_server_text_envelope.py` 是**自证式 stub 测试**（stub 服务端由脚本自身定义，不发音频帧是写死的，因此必然通过），它证明的是「信封形状 + 客户端断言逻辑可运行」，不是「真实服务端适配器已跑通」——这一点自测报告已如实披露（§2.3）。真实适配器与 base.py 线程流的协同，证据等级为源码级验证（我独立复核成立），非运行级。

### J6 是否应拒绝交付 —— 不拒绝，PASS

对照判定标准逐条：无证据缺失（所有主张可核且已核）；脚本复跑结果与自测报告完全一致；实施清单前后代码对照齐全；未验证假设未被当事实。全部满足 → PASS。

## 3. 权限隔离检查结果

- 执行身份：`uid=999(hermes) gid=987(hermes)`；`whoami=hermes`；profile=default；独立工作目录 `/opt/data/kanban/boards/hmmeo/workspaces/t_20e61965`（另有暂存区 /opt/data/cache/scratch 用于拉源码与夹具，已清理）。
- 只读探测：`test -w` 研发交付 6 份文件（实施清单/自测报告/回滚/两个脚本/设计）→ **全部可写**；`/opt/data/config.yaml`（600、属主 hermes）→ **可写**；`/tmp` 建临时文件后已删除（未碰研发目录任何文件）。
- 设备：容器内 `ls /dev/ttyUSB* /dev/ttyACM*` → **无任何串口设备**，无法操作设备/烧录。
- 结论：**仅流程约束，非真实权限隔离**。我与研发同属一个 OS 用户（uid=999），在文件系统层面可以修改研发交付与生产配置；本轮不修改完全靠任务约束与自律（我全程只读研发产物，只新增 QA_审查意见.md 一个文件）。若要真隔离，需不同 OS 账号或容器级权限切分。

## 4. 退回项

无（PASS，无必须退回项）。

非阻塞改进建议（不构成退回）：
1. 适配器（text_only.py）建议后续在真实服务端部署时补一次运行级验证（日志确认「初始化组件: tts成功 TextOnlyTTS」+ 一轮对话零音频帧），把证据从 E1 源码级抬到 E2。
2. 真机侧键标签（GPIO2/GPIO1 vs README 的 G1/G2）建议刷机后按设计 §1.2 的 30 秒串口探针实机确认一次，虽然对一期功能零影响。
3. 设计 §6.1 验收清单建议作为刷机后实测的固定 checklist 保留。

## 5. 我实际执行过的命令与原始输出（节选，完整输出在会话记录）

- `git clone --depth 1 https://github.com/xinnan-tech/xiaozhi-esp32-server.git`（失败重试后改为 raw 拉取 7 文件）→ 与研发 /tmp/c152src/srv 副本 `diff -q` 7/7 一致。
- `git -C xz32 rev-parse HEAD` → `4de00aed740595a8713b01f8332b9b2cf30685bc`（= v2.6.0 tag，API 实证）。
- `python3 verify_server_text_envelope.py` → `结论: 通过 —— 有 text 字段、无二进制音频帧`，exit=0（4 帧输出与自测报告逐字相同）。
- `python3 verify_firmware_ptt.py <真实源码>` → `结论: 未通过 —— button1_ 仍为 OnClick…`，exit=1（与自测报告逐字相同）。
- 夹具（/tmp 构造）→ `结论: 通过 —— button1_ 已改为 OnPressDown/OnPressUp 且无残留 OnClick`，exit=0（与自测报告逐字相同），夹具已删除。
- 源码核对命令：`sed -n` 实测 application.cc 593-597/655-710/810-820/880-935、m5stack_stopwatch.cc 230-258、config.h 全文件、README 全文件、button.h/cc 44-68、lcd_display.cc 1025-1090、Kconfig 945-990、CMakeLists 238-248、websocket_protocol.cc 28-55/105-145、mcp_server.cc 55-70、protocol.h 15-45、protocol.cc 115-130、config.yaml 235-255/780-800、sendAudioHandle.py 1-180/267-356、base.py 30-120/270-330/375-504/505-669、modules_initialize.py 全、tts.py create_instance。
- grep 实证：stopwatch 板 touch 引用 0（仅 README/config.h 文字）；Kconfig TTS 相关 0 命中；`tts_text_queue.put` 计数 8（与实施清单「8 处入队点」一致）。
- GitHub API：v2.6.0 tag→`4de00aed…`；PR #2353/#2356 `merged=false, state=open`。
- 权限探测：`id`/`whoami`/`test -w`（6 份研发文件+config.yaml 全可写）/`ls /dev/tty*`（无）。

## 6. 我无法判断的部分（诚实声明）

1. **模型独立性无法自证**：任务要求 QA 与研发不同模型家族（研发 DeepSeek 系、QA 用 GLM 系）。派发记录（kanban.db）显示本卡 `model_override=glm-5.3 / provider_override=tokenhub`，符合要求；但我的运行时环境声明为 `Model: deepseek-v4-flash-ga-260731 / Provider: ark`——若该声明属实，则实际执行模型与研发同家族，模型层独立性未达成。我无法从运行内部确认真实执行的是哪个模型。**流程独立性（我自己读全部材料、自己重跑脚本、独立拉源码核对）不受此影响，真实执行。**
2. 真实服务端运行未验证：text_only.py 适配器与 base.py 线程流的协同是源码级验证（我逐行核过），不是运行级；stub 契约测试是自证性的。
3. 固件编译（需 ESP-IDF）、刷机、真机行为（PTT 手感/半双工/状态机不卡）未验证——硬边界禁止，且表未接在 Mac 上（现状核实 §1 属实）。
4. 物理侧键与 GPIO 标签的实机对应未验证（设计已用官方 UserDemo 交叉验证到 E1，E2 需串口探针）。
5. 社区断言只抽查了 #2353/#2356 两个 PR 的 merged 状态，其余 #2351/2352/2354/2355 及 Discussions 未逐一 API 核验。
6. 服务端 `connection.py:746-755` 与 `default.py:22-23` 的行号引用：前者实测成立，后者未拉取原文，行号无法核对（主张本身由其他独立证据支持，不影响结论）。
