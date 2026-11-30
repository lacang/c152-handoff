---
permalink: vault/09-projects/c152-秒表对讲机/qa-v3-审查意见
title: QA_v3_审查意见
type: note
---

# QA v3 审查意见（独立质量审查）

**结论先行：CONDITIONAL（有条件通过）。** 研发 v3 方向正确、证据不造假、源码行号绝大多数准确、整包镜像真实可校验、未越界、L1/L2 缺失判断成立；但验证脚本的验证对象错位（没跑 S2 新代码本体）、含一条硬编码假断言、多处运行前提与回滚步骤未覆盖，不足以给 PASS，也没有致命错误或造假，不到 REJECT。放行条件见文末第四节。

## 首段：独立性自检

- **模型与家族**：本卡 QA 运行模型 `hy4@tokenhub`（hunyuan 系）；研发卡 `t_84d340b1` 为 `deepseek-v4-pro@deepseek`（deepseek 系）。二者家族不同，符合 P1_05 §五/§九"不得用同族模型自审"的独立性前提。
- **是否发生模型切换**：查 `state.db.session_model_usage` 本卡 session `local-9885f611…` 的**全部分行**，仅 1 行 `hy4@tokenhub`（api_call_count=5、输入 102043、输出 32692、cost_status=unknown），无 failover、无压缩行、无同族污染。全库确有 `deepseek-v4-flash-ga-260731@ark`、`glm-5.3@tokenhub` 等历史 failover 行，但均属其它 session，与本卡无关。**本会话未发生模型切换，不触发 P1_05 §九"核心判断在污染之后须自我降级为 CONDITIONAL"的强制降级**——本意见给 CONDITIONAL 是证据本身不足所致，与模型降级无关，特此区分。
- **证据纪律**：未采信 L1 摘要直接下结论。独立读取了 L1+L2 四份交接、impl_v3 四份交付物全文；独立执行 `verify_text_envelope.py`（EXIT=0）；独立核对固件源码（`xz32` git HEAD=`4de00aed740595a8713b01f8332b9b2cf30685bc`）、服务端 8 文件快照、`create_instance` 加载链、`sendAudioMessage`/`_wait_for_audio_completion`、`base.py` worker、`config.yaml` 行号、整包镜像 `stat`+`sha256`、`git status`+`mtime` 越界、`session_model_usage` 全分行。
- **边界**：仅拿到 L1+L2，全程未读 L3；**未修改 impl_v3 下任何文件**（只读、只执行）；未碰设备、未编译、未烧录。
- **预算留痕**：P1_10 口径 `qa_call_count=5`（session_model_usage.api_call_count 合计），按任务正文的工具调用轮次约 11 次，两者均 < 20；已主动写 `[BUDGET-WARN]` 评论与 `[阶段性结论]` 评论（后者在第 30 次前），`budget_status=WITHIN`。

## 一、六项逐项结论

**1. 实施清单是否覆盖 S2 与 PTT 两处，行号是否与源码一致（自己核）——覆盖，行号基本属实。**
落点：改动点 1 固件 PTT（`m5stack_stopwatch.cc:236-245` OnClick→OnPressDown/OnPressUp+`StartListening/StopListening(ManualStop)`，保留配网守卫）；改动点 2/3/4 服务端 S2（新建 `core/providers/tts/text_only.py` + `config.yaml` 249 行 `TTS: EdgeTTS→TextOnlyTTS` + 785-792 行 TTS 块新增 `TextOnlyTTS`）。我逐行核过：`m5stack_stopwatch.cc:236-245`（236 `InitializeButtons()`、238 OnClick→ToggleChatState、240-243 配网守卫、244 调用、245 `});`，与清单"改动前"逐行吻合）、`button.h:17-18`（OnPressDown/OnPressUp）、`application.h:105-111`、`application.cc:663-708`（start→Speaking、stop→Idle 且仅 ManualStop 发 SendStopListening、sentence_start/stt 上屏）、`application.cc:814-816`（Start/StopListening 置事件位）、`application.cc:882-916 / 918-933`（HandleStart/StopListeningEvent，927-931 确认非 Listening 态松手为空操作）、`protocol.cc:119-127`（IsTimeout 120s）、`sendAudioHandle.py:128-129`（空音频列表直接 return）、`282-346`（send_stt_message 344 发 `tts start`）、`config.yaml:249`（`TTS: EdgeTTS`）、`785-793`（TTS 块、EdgeTTS、DoubaoTTS）、`core/utils/tts.py:33-41`（create_instance 反射）、`base.py:369-411`（worker）、`568-607`（_get_segment_text 只推进 processed_chars、不改 tts_text_buff——这是研发"LAST 时仍能拿全文"的依据，属实）。另核 `core/utils/modules_initialize.py:102-111`：`tts_type = select_tts_module if "type" not in tts_config else tts_config["type"]`，即按 `type=text_only` 传 `create_instance`，去找 `core/providers/tts/text_only.py`，**研发适配器命名链正确**。
小瑕疵：改动点 4 总表写"792 行后新增"、正文写"785–792 行 TTS 块"、示例又把 792 行注释删掉；真实 792 是 EdgeTTS 块内 `# language:` 注释，791 才是 `output_dir`。行号大方向对，措辞与示例不严谨，不影响可执行。
未逐行覆盖：`connection.py:1070-1076`（chat 入队点，清单"依据"引用）——如实列为未核项。

**2. `verify_text_envelope.py` 是真跑通还是伪造输出——真跑通，非伪造；但"10/10"被过度解读。**
我独立执行 `python3 verify_text_envelope.py`：10 通过 / 0 失败 / 0 跳过，`EXIT=0`，输出与自测报告所贴逐字一致；依赖快照 `xz_srv_qa_files` 8 个文件真实存在（`config.yaml`、`connection.py`、`sendAudioHandle.py`、`tts/__init__.py`、`tts/base.py`、`tts/dto/dto.py`、`utils/modules_initialize.py`、`utils/tts.py`），脚本确实用 stub 补依赖后 import 了真实 `sendAudioHandle.py`。我核 `send_stt_message`（发 `stt`+`tts start`）、`sendAudioMessage`（FIRST→`sentence_start` 带 text、LAST→`tts stop`、空音频零帧）、`send_tts_message` 源码，信封契约 `stt → tts start → sentence_start → tts stop` 在真实代码下成立、零音频帧，A1/A2 结论属实。
但两点必须指出：
- **验证对象错位（最根本）**：A 部分是手工调用 `send_stt_message` 再手工喂 `sendAudioMessage(FIRST, [], full_text)` 与 `sendAudioMessage(LAST, [], None)`，**从未 import/执行 `text_only.py`，也从未运行 `base.py` 的 TTS worker**。脚本证明的是"把 FIRST/LAST 空音频喂给既有下游函数时信封正确"，不是"S2 新代码 `text_only.py` 能被实例化、能产出这两条队列消息、与 worker 集成不崩"。研发自测报告"由真实服务端函数产出并验证通过"容易被读成整链路已验。
- **A3 是注水的假断言**：`record("A3 …", conn_never_hangs := True, …)` 把常量 `True` 传给 `ok`，根本没调用 `send_tts_message('stop')` 去观测是否卡；注释所称 `send_tts_message('stop')` 未执行。10 项里至少 1 项无检测力。文字模式不卡这个现象是被 A2 的 4 条消息（含 `tts:stop`）间接证明的，不是被 A3 证明的。

**3. 回滚方案是否可执行（固件与镜像路径是否真实存在）——固件侧可执行且有强校验，服务端侧基本可执行但不完整。**
固件：`/opt/data/firmware/xiaozhi-stopwatch-v2.6.0/merged-binary.bin` 真实存在，`stat`=11,374,509 字节，`sha256`=`eeef93ae6ff09b7fe2aee8fd3099d4cbcfb1f87428fa6708e3eff5798c615c03`，与 L2 的 `eeef93ae…c615c03` 及大小吻合 → 路径 B（刷整包）可执行、可校验。路径 A `git checkout 4de00aed -- m5stack_stopwatch.cc`：`xz32` 仓库 HEAD 即该 commit，可行。
服务端：`git checkout 242a7019 -- config.yaml` + `git clean -f core/providers/tts/text_only.py` 指向真实服务端仓库，但当前 8 文件快照**无 .git**（自测报告已明说），命令在现环境跑不了；未给服务端仓库路径、未验证 `242a7019` 在该仓库存在、无基线校验手段（固件侧有 sha256 + esptool `Hash of data verified`，服务端侧什么都没有）。"删新文件 + 还原 config 两处"是纯手工。
双方都没写的一步：`config.yaml` 由 `initialize_modules` 在**启动期**加载（`modules_initialize.py` 读 `selected_module.TTS` 后 `create_instance`），改回 EdgeTTS 后**必须重启服务/重新初始化 TTS 模块**才生效；回滚.md 只描述改文件，未提重启，也未说明改完如何验证。

**4. 研发是否越界（是否改了 impl_v3 以外的文件）——未越界。**
- impl_v3 四文件 mtime 03:33-03:34，落在研发时段（03:27-03:37）内。
- 交接四文件 mtime 03:26（早于研发卡开始），是上游/框架产物，非研发越界。
- `xz32` / `xz_srv_qa_files` 源码快照近 30 分钟**零改动** → 未碰 `/opt/data` 下任何现有固件、源码、配置。
- `git status` 里 impl_v3 之外的改动（`P1_11_P2权限隔离预研.md` 03:40、`PROJECT_INDEX.md` 03:40、`06_Operations/项目状态.json` 03:46、submodule `m` 标记、`PROJ-2026-007` 目录）mtime 均**晚于研发完成 03:37**，属其它并行任务/框架更新，不是研发产物。
结论：产出严格限于 impl_v3 四文件，遵守研发卡硬边界。

**5. 研发自测报告里「L1/L2 缺失了什么」的判断是否成立——基本成立（5 条属实）。**
逐条核：① L2/L2研究写的源码快照路径 `t_3447ee18` 已失效（find 未见），成立；② 服务端快照仅 8 文件、缺 `asr`/`vllm`/`tts.dto`/`utils.tts` 等依赖，脚本用 stub 补齐，成立；③ S2 落点 L1 只说"服务端 1 处"、L2 服务端关键位置确实未列 `core/utils/tts.py:33-41` 的 create_instance 反射加载点（我核过，它是"按 type 反射"选型的关键），建议补该条成立；④ L2 只写 `config.yaml:58-82, 239-249`（239-249 是 selected_module 区），TTS 定义块 785-792 既无行号也无内容，比研发说的还缺一点，成立；⑤ 固件侧 L1 五条事实 + L2 行号 + 现场核对足以写出改前/改后，无需 L3，成立。"信息够用但 L2 该补源码快照路径与 TTS 反射加载点"成立。
小保留：①②本质是**环境漂移/快照不完整**，不是 L1/L2 文档本身缺内容，措辞略不严谨；不影响结论。

**6. 有没有研发和你都没发现的问题——有，以下均为独立读源码后新发现的盲点，研发四份交付物与 L1/L2 均未覆盖。**
- (a) **验证对象错位**：`text_only.py` 从未被 import/实例化/驱动；`base.py` worker 从未运行。见第 2 项。这是整份交付最大的风险：一切"验证通过"都建立在既有 `sendAudioHandle` 上，新增的适配器与 worker 集成处于零验证状态。
- (b) **A3 假断言 + 论证链错误**：`conn_never_hangs := True` 恒真；实施清单"天然规避 S1 卡死，因 `hasattr(conn,'audio_rate_controller')` 为假而跳过 `_wait_for_audio_completion`（303）"——真实 `send_tts_message('stop')` 的 303 行是**无条件** `await _wait_for_audio_completion(conn)`，310 行的 hasattr 只守卫 `stop_sending()`；真正短路发生在 `_wait_for_audio_completion`（56-79）**函数内部** 63 行的 hasattr。结论碰巧对，理由错。
- (c) **长连接复用下 S1 卡死风险未排除**：MockConnection 故意不设 `audio_rate_controller`；真实 conn 一旦本连接发过音频（或开过 stop 提示音），`_get_or_create_rate_controller`（148-206）会把 controller 挂到 conn 上，此后 `_wait_for_audio_completion` 守卫为真 → `await queue_empty_event.wait()` + `asyncio.sleep(playback_time)`；文字模式无音频包时该 event 可能不 set → 卡/固定延迟。"天然规避"只在冷启动/新连接成立，长连接不成立，双方材料都没讨论。
- (d) **`enable_stop_tts_notify` 隐式前提**：`send_tts_message(stop)` 295-301 若该开关为 true 会读 mp3 并 `sendAudio` 发真实音频帧，破坏"零音频帧/不出声"。当前 `config.yaml:71` 为 false，但方案未把它列为前置条件或回滚保证项。
- (e) **"限长 2-3 句"被实现成静默截断**：`text_only._limit_sentences` 按正则取前 3 句、丢弃其余，用户看不到后半段回复且无任何提示。L1 原意是"服务端限长让回复变短"，研发实现成"截掉后文"。验证脚本没测长文本，未验证项里也没列。
- (f) **回滚缺重启/重新初始化步骤与校验**（见第 3 项）。
- (g) **`text_only` 覆写与父类语义差异的边缘路径**：父类 `_process_remaining_text_stream`（639-655）会调 `to_tts_stream(remaining_text)` 并推进 `processed_chars`；研发版直接把全文塞 `SentenceType.FIRST` 入队。worker 在 393（`ContentType.FILE`）与 400（`LAST`）两处都会调它；若某消息既是 FILE 又是 LAST 会调两次、塞两条 FIRST(全文)，产生重复 `sentence_start`。另 `text_to_speak` 覆写返回 None，FILE/`_process_audio_file_stream` 路径未验证。

## 二、已确认成立的部分（不因 CONDITIONAL 抹掉）

方向正确（S2 = `text_only.py` 适配器 + config 两处，create_instance 按 `type` 加载、命名链经我独立核对成立）；行号绝大多数与源码一致；脚本真跑通、输出非伪造；信封契约与零音频帧在真实源码下成立；固件镜像真实、sha256 与 L2 吻合、git HEAD 与基线一致、回滚路径 B 可执行可校验；未越界；L1/L2 缺失判断成立；独立性证据完整（本卡全程单一 `hy4@tokenhub`，无 failover）。

## 三、未覆盖项（如实声明）

无完整 xiaozhi-server 环境，未实跑 `text_only.py` + `base.py` worker 集成；未编译固件、未真机验 PTT 状态机；未逐行核 `connection.py:1070-1076`；未验证服务端 git 基线 `242a7019` 在真实仓库存在；未实测长连接残留 controller / `enable_stop_tts_notify=true` / 长文本截断 / FILE+LAST 边缘路径；未验证 `TTSProviderBase.__init__` 完整参数与 `text_only.TTSProvider(config, delete_audio_file)` 在真实运行期是否完全匹配（仅静态核对）。

## 四、放行条件（CONDITIONAL → PASS 需补齐）

1. 补一个真正实例化 `text_only.py` 并驱动 `base.py` worker 的集成验证（至少证明它能产出 FIRST(全文)/LAST 空音频两条队列消息、不崩）；做不到则把"text_only.py 未经实跑"明确写进未验证项，**不得再用"10/10 通过"暗示整链路已验**。
2. 删除/重写 A3 假断言，改为真实调用 `send_tts_message('stop')` 并观测；修正"天然规避 S1 卡死"的论证（是 `_wait_for_audio_completion` 内部守卫，不是 303 行 hasattr）。
3. 补充并验证四个前提：长连接残留 `audio_rate_controller` 时的行为、`enable_stop_tts_notify=false` 依赖、长文本截断语义（显示还是丢弃）、服务端回滚须重启/重新初始化 + 校验手段。
4. 修正改动点 4 的 792 行表述与"改动后"示例，使其与真实 config.yaml 结构一致。

## 结尾

**CONDITIONAL。** 理由：没有造假、没有越界、方案方向与源码行号经独立核对基本属实、固件回滚资产真实可校验，因此不 REJECT；但验证脚本只验证了既有下游函数而未验证 S2 新代码本体、含一条硬编码假断言、"天然规避卡死"论证错误、长连接/notify/限长/回滚重启等前提与步骤均未覆盖，不满足"独立读取足够原始证据并确认链路成立"的 PASS 门槛，尤其卡面硬规则明确"不得只凭 L1 摘要给 PASS"，而此处连研发自测的"10/10"都不足以支撑 PASS。补齐第四节四项后可复审转 PASS。

---
收尾字段（P1_10）：`qa_call_count=5`（session_model_usage.api_call_count 合计；工具轮次约 11）、`qa_input_tokens=102043`、`qa_output_tokens=32692`、`qa_cost_usd=UNKNOWN`（state.db 记 0.0 但 `cost_status=unknown`，按规则不得当作 0 或免费）、`qa_actual_routes=['hy4@tokenhub']`（本卡 session 全部分行，无 failover/压缩行）、`budget_status=WITHIN`（已主动留 `[BUDGET-WARN]` 与 `[阶段性结论]`）、`qa_duration_seconds≈560`（first_seen 1795808505 → last_seen 1795809066，截至独立性核查时）。