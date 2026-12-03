# 2026-12-02 PTT 对话失败记录

## 用户操作

用户按住左侧黄色按键，说了几次短句后松开；设备没有语音回复。

## 服务器只读日志

- 04:20:19.371（北京时间）：同一生产进程记录一次豆包提供方 `RuntimeError` 并发出 `turn.error`；该旧日志同样没有保留供应商错误码。
- 04:26:37.833（北京时间）：Bridge 收到并接受 `turn.start`。
- 设备与本机 Bridge 的 WebSocket 连接仍保持在线。
- 04:27:59.568：Bridge 记录豆包提供方抛出 `RuntimeError`，并返回 `turn.error` / `turn_failed`。
- 该轮没有记录 `asr.final` 或 `tts.start`；所以失败发生在识别结果或回复音频下发之前。
- 当前生产日志只记录异常类型，不记录提供方机器错误码；无法从这轮日志判断拒绝原因。日志没有保留录音或转录文本。

## 判断与后续

按键和设备到 Bridge 的控制链路已确认有触发；豆包实时语音这轮仍未通过。不能据此宣称对讲可用。Bridge 增加了音频帧数、时长、峰值幅度的脱敏统计；不记录录音或转写。豆包机器错误码单独记录并随 `turn.error` 返回；空音频明确返回 `audio_empty`。固件本地副本会在语音主界面短暂显示失败提示。

## 诊断补丁部署记录

- 04:43（北京时间）：备份并更新生产 `/opt/c152-bridge/c152_bridge/app.py` 与 `doubao_voice.py`，只改 Bridge 的轮次队列边界和脱敏诊断；未改环境文件、凭据、反向代理、Hermes 或端口。
- 生产备份位于 `/var/lib/c152-bridge/backups/`，文件由 root 持有、权限 0600。包含补丁前 `app.py`、`doubao_voice.py`；第一次备份脚本中断留下的额外 `app.py` 副本也保留。
- Bridge 重启后 `systemctl is-active` 为 `active`，本机 `/healthz` 返回 200。设备于 04:44:16 重新完成 WebSocket 握手并收到 `session.ready`；证明自动重连正常，不代表语音收发通过。
- 04:42 曾因备份脚本的权限调用失败而意外先重启了一次未修改的 Bridge；服务健康检查恢复 200，设备 04:42:51 重新握手。随后已完成正确备份、补丁和再次重启。没有清除或覆盖项目文件。
- 04:56（北京时间）：再次备份相同两个文件，增加豆包协议错误与 Bridge 内部协议错误的固定错误码（例如 `invalid_json`、`tool_call_unsupported`、`response_before_brain_route`）；不记录原始异常或负载。`py_compile` 成功，Bridge 重启后 active/health 200，设备于 04:56:50 自动重连并收到 `session.ready`。
- 05:11（北京时间）只读复核：Bridge 仍为 active，`127.0.0.1:8765/healthz` 正常；最近设备连接为 05:06:29 建立的 WebSocket。刷机后无 `turn.accepted`、`asr.final` 或 `turn.error` 事件，故尚无新的真实语音诊断。

## 06:45–06:48 真机三轮反馈

- 06:45:56、06:46:32、06:46:43 分别收到三轮 `turn.accepted`，三轮音频均已由设备送达 Bridge。
- 音频统计分别为 18 帧/720 毫秒/峰值 12976，23 帧/920 毫秒/峰值 32752，25 帧/1000 毫秒/峰值 17304。峰值 32752 接近削波；另外两轮峰值正常。此前没有 RMS 统计，不能据峰值独自判断音量是否合适。
- 前两轮在用户开始下一轮时收到 `turn.cancelled reason=user_interrupt`，所以旧轮被中断；第三轮未被中断，06:47:59 豆包返回 `55000000`，Bridge 发出 `voice_provider_error`。该轮没有 `asr.final` 或 `tts.start`，失败发生在豆包识别/生成回复之前。
- 结论：按键触发、麦克风采集、PCM 上行及 WSS 到 Bridge 的链路已得到实证；豆包实时语音目前不可用。此前固件与音频上传不是本轮的直接故障点。
- 豆包官方错误码文档将 `55000000` 描述为“服务暂时出现问题，本次识别未能完成”，建议稍后重新开始识别，并称少量出现通常为偶发；此错误本身不能证明设备音频格式有错。Seeduplex 文档的当前配置要求为 16kHz、PCM16 单声道，推荐每 20ms 发送 640 字节并按实时节奏推送；本 Bridge 已按此拆包和限速。参考：[官方错误码](https://docs.volcengine.com/docs/doubao-voice/error-query-new?lang=zh)、[Seeduplex 接口协议](https://docs.volcengine.com/docs/doubao-voice/end-to-end-real-time-voice-full-duplex-version?lang=zh)、[接入必读与音频质量范围](https://docs.volcengine.com/docs/doubao-voice/access-must-read?lang=zh)。

## 07:01 与 07:08 用户确认的 A 键测试

- 07:01:23 Bridge 收到新 `turn.start`；07:01:39 收到 93 帧、3720 毫秒 PCM，峰值 25112（约 -2.3 dBFS）、整体 RMS -29.0 dBFS。音量落入官方建议范围。
- 用户随后澄清，07:01 轮次是本人按黄色 A 键操作，属于真实测试，不是幽灵触摸，也没有证据表明设备自行录音。
- 07:02:50 豆包在 `await_model` 阶段返回 `55000000`，无 ASR、脑路由或 TTS 输出。供应商追踪号：`2026120207012300C6A87505ACC84D839E`。
- 07:08 再次按黄色 A 键测试，95 帧/3800 毫秒，峰值 20240（约 -4.2 dBFS）、整体 RMS -24.9 dBFS；07:09:36 仍在 `await_model` 阶段返回 `55000000`。供应商追踪号：`2026120207080702B2A9E2F2B2BB4DA79B`。两轮输入质量合格，均无 ASR 或 TTS 输出。
- 固件审查发现主界面触摸任意位置持续 280 毫秒即可触发录音，与滑动菜单共用整屏触摸区域。已移除隐藏的触摸启动对讲路径；物理 A 键按住对讲、蓝色 B 键长语音保留，触摸仅用于导航。用户确认此前测试使用 A 键，因此此修正不是本次豆包失败的根因。

## 诊断补丁

- 06:57（北京时间）：对 `/opt/c152-bridge/c152_bridge/app.py` 与 `doubao_voice.py` 做最小诊断更新；只追加累计 RMS 分贝统计、豆包阶段及 `X-Tt-Logid` 安全追踪信息，未记录音频、转录、密钥或请求负载。
- 修改前两个文件已备份到 `/var/lib/c152-bridge/backups/`，文件名时间戳 `20261202-065735`，备份为 root 所有、权限 0600。
- 远端 `py_compile` 成功；专用 `c152-bridge` 重启后为 `active`，设备 06:58:13 重新握手，刷机后 07:07:11 再次收到 `session.ready`。07:18 已部署错误 `type`、`param`、关联 `event_id` 和 45 秒接收超时；07:36 又部署上行帧抵达跨度、豆包音频块数/发送跨度及提交后等待时长，备份为 `/var/lib/c152-bridge/backups/20261202-073617-app.py`。第二次部署曾因替换文件属主为 root 导致专用服务账户无法读取，07:36:49 修复权限并恢复，07:36:53 设备重新收到 `session.ready`。这些诊断不代表真实语音已恢复。
- 固件变更构建通过并于约 07:06 刷入，镜像 SHA-256：`446c79ada2c99a5cf6cb5a8b5ba0d76c7e2ac50a6c44c06d44f9b41c806415e5`；保留设备 NVS 配网数据。该版本取消隐藏的触摸长按开麦，A/B 物理键操作不变。
- 本地 Bridge 模拟测试现为 8 项通过，覆盖 Seeduplex 事件构造、`session.failed`、关闭确认、PTT 路由、音频回传、超时、取消隔离和错误遥测。`git diff --check` 通过。诊断部署不代表真实语音问题已修复。

## 可提交给豆包技术支持的问题描述草稿

> 我们接入豆包实时语音模型 3.0（Seeduplex），WebSocket `/api/v3/duplex/realtime/dialogue` 握手与 `session.create` 成功。按文档发送 16 kHz、PCM16、小端、单声道音频；Bridge 将设备 40 ms 帧拆为 20 ms/640 字节 Base64 JSON 包，实时节奏发送，并提交 `input_audio_buffer.commit`。两次真实设备请求均收到 `55000000`，发生在 `await_model` 阶段，未收到 ASR 完成或 TTS 开始事件。能否协助核查以下追踪号对应的服务端错误详情、音频解码/识别是否开始、账号资源开通与配额状态？
>
> - 北京时间 2026-12-02 07:01:23–07:02:50；LogID `2026120207012300C6A87505ACC84D839E`；93 帧，3.72 秒，RMS -29.0 dBFS，峰值 25112（约 -2.3 dBFS）。
> - 北京时间 2026-12-02 07:08:07–07:09:36；LogID `2026120207080702B2A9E2F2B2BB4DA79B`；95 帧，3.80 秒，RMS -24.9 dBFS，峰值 20240（约 -4.2 dBFS）。
>
> 两次请求均未附带录音、转写文本、API Key 或其他凭据。若提交工单，请由控制台账户持有人在安全的官方渠道提供项目/App 信息。

该草稿只供用户审阅并通过官方渠道提交；本工作区未向供应商发送消息。

## 08:24–08:38 路由根因与生产修复

- 对一段 4.22 秒的合成普通话 PCM 做真实 Seeduplex 请求：服务返回最终 ASR，并直接生成原生 TTS，但没有 `response.function_call_arguments.done`。因此，单靠系统提示词要求“调用大脑工具”并不可靠；生产 Bridge 等待函数调用时会把豆包直接回答判为 `response_before_brain_route`，随后对设备只报失败，正好解释“音频已上传但没有可听回答”的一类故障。此前观察到的 `55000000` 仍是另一类供应商服务错误，不能混为一个根因。
- 对照验证两种时序：ASR 完成后发送 `response.cancel`，等待 `response.canceled` 确认，再发送 `speech_text_buffer.replacement.append` 与 `.commit`，两次都收到豆包合成音频。未将探针文本写入 Feiyu/Hermes 对话，不保存音频或转写；没有增加后台模型调用。
- 本地 Bridge 已改为“最终 ASR 文本→当前所选大脑→豆包替换文本 TTS”。豆包在 ASR 前产生的原生文字/音频会被取消并丢弃；在收到大脑回答后才允许转发生成音频。`python -m unittest discover -s tests -v` 8/8 通过；`py_compile` 和 `git diff --check` 通过。
- 08:34–08:37 仅将已测的 `run_turn()` 与 adapter 的必要方法合并到服务器当前源码，不覆盖服务器其他版本差异。生产备份 `/var/lib/c152-bridge/backups/app.py.20261202-083639.pre-asr-route`、`doubao_voice.py.20261202-083639.pre-asr-route` 均 root:root、0600；活动文件为 `c152-bridge:c152-bridge`、0640。专用 Bridge 重启后 active、health 200；手表 08:37:20 收到新 `session.ready`。
- 08:38:20 检查时尚无新的按键轮次。故目前确认到设备重连为止；尚未证明真实手表的一轮“ASR→所选大脑→TTS→扬声器”。下一次只做单轮黄色 A 键短句，核对 `asr.final`、后端回答、`tts.start`、音频下行及实际声音。若仍失败，使用该轮新阶段和 LogID继续定位；不连续盲测，也不刷固件（本修复在服务器 Bridge）。

## 08:43–08:46 生产代码受控语音往返

- 为避免污染大肥鱼共享持久上下文，用临时内存 mock 大脑代替真实聊天后端；将一段 Mac 系统语音合成为 3.04 秒、16kHz PCM，按设备 40ms 帧节奏送入当前服务器生产版本的 `BridgeSession.run_turn()`。
- 实际豆包会话完整通过：最终 ASR → mock 大脑返回 → 替换文本合成 → `turn.completed`。模拟设备接收端获得 `tts.start`、`tts.end` 与 85 帧/110,585 字节音频。没有输出转写、保存录音或写聊天数据库；临时音频和脚本已清理。此轮产生一次短语音 API 用量，实际金额按供应商账单。
- 这把验证提升到“生产 Bridge Python 轮次 + 真实豆包 ASR/合成”的受控往返，但仍不是手表真机：未调用真实 Feiyu/Hermes 大脑，也未验证固件按键、WSS PCM 上行及实体扬声器。设备服务端日志截至 08:46 仍只有 08:37:20 的 `session.ready`，没有新的真实 `turn.start`。
- 下一步现在只需设备上的一次黄色 A 键短句。若你已操作但设备无声，我按时间戳查本轮 `turn.accepted`、音频帧、`asr.final`、大脑阶段、TTS 与下行；若还没有操作，请按住黄色 A 键说“你好，请回复收到”，松开后等一次回复即可。

## 08:49–08:52 取消确认期间的 ASR 事件竞态

- 复查当前路由时发现：若 Seeduplex 先发原生文本/音频，Bridge 会在处理主事件前进入 `wait_for_response_cancelled()`；该函数原先会循环读取 socket 直到取消确认，却丢弃等待期间读到的所有中间事件。如果最终 ASR 恰好在原生输出和取消确认之间到达，主轮次就可能永远等不到它。这是代码路径确认的潜在竞态，尚非新一轮真机失败证据。
- Adapter 现在在等待取消确认时使用原始 socket 读取，丢弃被取消的回复事件，把其他事件按顺序暂存；收到取消确认后再交给正常轮次读取。新增 mock 顺序覆盖“ASR 增量、ASR 最终、原生音频、取消确认”，确认 ASR 保留且原生回答仍被丢弃。全套本机回归 9/9 通过。
- 08:52 部署 adapter 单文件到生产，备份 `/var/lib/c152-bridge/backups/doubao_voice.py.20261202-085201.pre-asr-event-buffer`，Bridge active/health 200，手表 08:52:27 重连收到 `session.ready`。重启后暂无按键轮次；该竞态修复尚无真机验收。

## 08:54 真机短句验证

- 用户在 08:54:25 按黄色 A 键完成一轮短句。Bridge 收到 `turn.accepted`，28 帧/1120ms PCM，RMS -25.3 dBFS、峰值 15104；08:54:31 收到最终 ASR。音频电平在可用区间，按键、采集、WSS 和豆包识别均通过。
- 08:54:33 在调用唯一已配置的 Feiyu 大脑时 Bridge 捕获 `RuntimeError`，返回 `turn.error code=turn_failed`；没有 `tts.start`，因此这轮无语音回复。此次故障定位到大脑响应边界，不能归因于按键、豆包 ASR 或音频帧格式。
- Feiyu 网关 `GET /health` 返回 HTTP 200 且 session 存在；网关 `/ask` 对内部 DSH 失败也返回 HTTP 200、JSON `ok:false`。Bridge adapter 只把它统一转换为 `RuntimeError("Feiyu gateway reported a task error")`，生产 app 日志又只记异常类型，因此这轮具体 DSH 错误原因没有保留下来。未重放该用户请求，避免重复污染共享上下文或产生额外模型费用。
- 下一项工程工作是把 Feiyu gateway/Bridge 错误转换为脱敏分类码，并为大脑失败提供清晰、可听的状态提示；之后再由用户决定是否做下一轮真机验证。当前状态：PTT→ASR 已真机打通；大脑→语音回复未打通。

## 当前结论修订

早前“Seeduplex 必须发 Function Calling 才能接大脑”的描述已过时：Function Calling 可作为供应商能力，但不保证模型每轮一定调用。当前生产架构以 ASR 完成事件为路由依据，并通过替换文本 TTS 保证所选大脑回答才会播出。此前部署的静音提交和 `items[]` 解析仍保留，但不再是语音路由主路径。设备按键/采集/WSS 已有真机证据，语音回复端到端仍待新的真机回合验收。

本地验证：Bridge mock 8 项通过；`git diff --check` 通过。固件候选产物需以本节最新哈希为准；编译不代表设备已刷入或真机语音已验收。

## 固件采集修正（已刷入）

复核 M5Unified 回调路径时发现：固件按键启动录音后立即申请 100 毫秒采集块，但回调仅接受 `kListening`，同时丢弃前 150 毫秒；因此第一个完整采集块会被丢弃，短句开头也可能被切掉。已修改为在 `kWarming` 与 `kListening` 两态均转发按键期间收到的完整 PCM；150 毫秒仅用于界面状态切换，不再抛弃音频。另在松键后等待最多 250 毫秒，让仍在录制的 100 毫秒缓冲块完成，再调用 `M5.Mic.end()`；超时仍会停止，避免设备卡住。M5Unified 文档源码说明 `end()` 会丢弃尚未完成的请求；这两项修正降低首尾截断概率，但需真机验证。

修正后本地 PlatformIO 编译成功；固件大小 4,413,568 字节，SHA-256：`92bbd61f4db063d22d599952bc39495b027022ae9d7023f1f0674139177f77f6`。该固件随后已刷入；真机语音闭环仍待验收。

## 真机更新

- 05:05 左右通过 `/dev/cu.usbmodem14201`（ESP32-S3 USB JTAG/串口，MAC `cc:68:c7:8b:ec:74`）刷入上述固件。esptool 写入镜像并报告 `Hash of data verified`；没有执行整片擦除，配网 NVS 未被主动清除。
- 05:06:30 服务器 Bridge 记录设备新建 WebSocket 连接，05:06:30.310 收到新的 `session.ready`；Bridge 仍 active、health 200。这确认刷写后设备恢复了 WSS 会话，不代表语音已成功。
- 等待用户进行一次短按键语音回合，以确认音频帧、ASR、脑路由、TTS 与扬声器是否完整闭环；当前尚无刷机后的 `turn.start`。

## 08:00 协议断点与修正

- 火山引擎 Seeduplex 官方协议明确：客户端停止发送音频后需发送 `input_audio_mute.commit`，否则服务端可能因上行音频流未保活而超时、无响应。原 Bridge 在 PTT 松键后仅发送 `input_audio_buffer.commit`，随后停止全部上行。
- 对 4.06 秒、16 kHz PCM 合成语音做了受控对照：只发送音频 commit 时仅收到 ASR 分段增量和 `input_audio_buffer.committed`；追加静音 commit 后收到 `conversation.item.input_audio_transcription.completed` 与 `response.function_call_arguments.done`。没有记录或输出转写，不调用后端大脑或 TTS，也未触发设备。
- 同一官方文档规定函数调用参数在 `response.function_call_arguments.done.items[]`。原 Bridge 仅读取顶层字段/单个 `item`，因此即使模型发出工具调用也会被判定为不支持。已增加官方 `items[]` 解析，并按 `call_id` 回传结果；冲突输入会明确失败，不会选错内容。
- 两项修正已部署生产 Bridge。备份：`/var/lib/c152-bridge/backups/20261202-080209-app.py`（静音提交前版本）；`/var/lib/c152-bridge/backups/20261202-080913-app.py`、`20261202-080913-doubao_voice.py`（数组解析前版本）。服务 active、health 200；08:09:33 手表重连并收到 `session.ready`。
- 本机 Mock 8/8、语法检查与 `git diff --check` 通过。仍未完成：设备上的最终 ASR→大脑→工具结果回传→豆包语音输出→扬声器实测。不能据合成探针或 Bridge health 宣称对讲已可用。

## 09:02–09:06 后端错误可观测性修复

- 09:02:49 部署并重启专用 Bridge。大脑 adapter 现在将 Feiyu 网关的失败按固定脱敏类别映射（超时、鉴权、额度、headless 退出、空回复、会话/任务错误），不记录网关原始错误内容。
- 失败时会尝试通过豆包替换文本 TTS 播报固定中文状态“我这边暂时连不上大脑，请稍后再试。”，并返回 `turn.error code=brain_unavailable` 及安全 `provider_code`；该提示不是大脑回答，不进入聊天历史。若豆包 TTS 本身不可用则设备仍可能无声，日志会保留阶段错误码。
- 生产活动文件哈希与本地预期一致；修改前备份位于 `/var/lib/c152-bridge/backups/`，文件为 root 所有、0600。服务 active、healthz 200，设备 09:03:09 重新收到 `session.ready`。
- 本机 10/10 Mock 回归、Python 编译检查、`git diff --check` 均通过。部署后尚未有新的按键语音轮次，故**状态提示是否能在这台设备上播出、以及大脑成功回复的完整扬声器链路，仍未真机确认**。不应把服务健康或模拟测试表述为已可用。

## 09:08–09:12 手表提示音队列修复与刷写

- 代码审查发现 Bridge 在大脑失败后先发送提示 TTS 帧、再发送 `turn.error`；原固件处理 `turn.error` 时会无条件清空 RX 音频队列，可能将刚收到的提示音截掉，造成“识别已完成却没有任何可听反馈”。
- 固件现仅对 `brain_unavailable` 保留已到达的下行帧，并显示“大脑暂不可用”；其它错误仍清空队列。PlatformIO 编译成功（RAM 30.3%、Flash 67.3%）。
- 09:11 左右通过 `/dev/cu.usbmodem14201` 刷入，设备 MAC 与已登记设备相符；未全片擦除，写入区 hash 校验通过。镜像 SHA-256：`ed0ad1c8b884ec6c58ac52d3111d4e90fc3ced15420f9d5190bc87a721bdc80a`。
- 09:12:34 服务端看到设备重新连接，09:12:35 收到 `session.ready`。这是刷写和 WSS 恢复证据，不代表麦克风、豆包、大脑与扬声器完成真机闭环。需要一轮黄色 A 键短句确认实际播报，并读取新的 `provider_code`（若后端仍失败）。
- 09:14 本机新增后端错误码映射用例后，Mock 回归为 11/11，通过语法与差异检查。服务器 09:12:35 手表重连后截至 09:13:24 未收到新 `turn.start`；提示音截断修复尚未通过真机按键验收。

## 09:16 刷后真机轮次：豆包未完成识别

- 用户确认按下黄色 A 键。Bridge 在 09:16:37 接受轮次，09:16:49 收到 73 帧 PCM（2.92 秒），RMS -27.1 dBFS、峰值 32752；音频首末帧跨度 11.629 秒。Bridge 实际将 146 个 20 ms 音频块送给豆包，跨度 11.649 秒，明显慢于实时节奏。
- 松键提交后继续等候 45.010 秒，豆包 WebSocket 没有给 ASR final 或其他终态事件，Bridge 以本地 `receive_timeout` 结束；LogID `20261202091637DF67415376B6EF4D6349`。没有路由到大脑，所以 Feiyu/DSH 不应被归为此轮故障点。
- 由于未到 ASR/大脑阶段，新的“大脑失败播报保留音频队列”修正没有被触发。本轮无 TTS，固件显示语音服务错误状态。
- 初步观察到高分辨率角色帧以 12 帧/秒在与麦克风/WSS 共用的主循环解码；对小设备实时发送可能造成调度竞争。09:24 已暂停按住说话时的动画帧绘制并重刷固件（新镜像哈希见工作日志）。这是待验证的优化假设；需再一轮短按键观察上行跨度和 ASR，若仍显著慢于 PCM 时长，则继续把音频发送从显示主循环剥离并核查 Wi‑Fi/TCP 发送延迟。

## 09:16 豆包服务台问题描述草稿

> 接入豆包 Seeduplex 实时语音接口。2026-12-02 09:16:37（北京时间）真实设备发起一轮 PTT；Bridge 收到 73 帧、16 kHz PCM16 单声道音频，逻辑音频长度 2.92 秒，帧抵达跨度 11.629 秒。Bridge 按协议拆为 146 个 20 ms / 640 字节音频块并发送，实际首末发送跨度 11.649 秒；随后发送 `input_audio_buffer.commit` 与 `input_audio_mute.commit`。45.010 秒内未收到 ASR final 或其他终态事件，Bridge 本地超时。关联 LogID：`20261202091637DF67415376B6EF4D6349`。请协助查看服务端是否收到完整音频、何处未完成识别、以及该 LogID 对应的服务端状态。此次未向工单附加录音、转写文本、API Key 或账户凭据。

草稿待账户持有人审阅后通过供应商官方安全渠道提交；本轮未联系供应商。

## 11:59 后复核：当前“按键无回复”的两类根因

- 生产全日日志显示，04:18:32–04:19:00 连续创建的 7 个 turn 有 6 个被下一次按键触发的 `user_interrupt` 取消，间隔约 4–9 秒。固件 `begin_capture()` 的既有设计是：A/B 新一轮开始前调用 `Bridge.interruptTurn()`，因此新按键会立刻取消仍在处理的上一轮。这不是按钮没触发，而是上一轮尚未返回时重复按键把它打断。旧主屏在 `Bridge.turnActive()` 时隐藏状态提示，容易让“正在识别/等待回复”看起来像没有反应。
- 另有独立供应商故障：06:47、07:02、07:09、09:17、10:23 的单轮记录有 `provider_code=55000000` 或 `receive_timeout`，均发生在 `await_model`，没有 ASR final/后端大脑/TTS；09:16 那轮 PCM 2.92 秒却跨 11.63 秒才到 Bridge，10:22 那轮 2.8 秒跨 9.5 秒。该证据说明实时上行调度仍需复测，不能把所有失败归为按键，也不能据此称豆包端到端可用。
- 两轮在 ASR 后失败：08:54 旧日志只有 `turn_failed`，当时未记录安全阶段，具体原因不可追溯；10:30 有 `asr.final` 后明确记录大肥鱼 `feiyu_session_error` 并返回 `brain_unavailable`。所以“豆包识别后没声音”还包含工作台连接失败这一路。
- 本地固件针对误判反馈作两项修复：Bridge 处理中在全屏角色图上显示小型中文状态条，录音期间显示“正在听”，提交后显示服务状态，避免把等待误当静默；收到 `brain_unavailable` 时只有 `notice_audio=true` 才保留已收提示音，否则清队列，避免错误地留住空/旧播放队列。
- 12:10 左右编译成功，RAM 103212/327680（31.5%），Flash 4414465/6553600（67.4%）；固件 SHA-256 `aa39de8603cd100c64f4ca8accaaf8243935d1ae4676dea074bbb35cc4398275`。普通 PlatformIO 上传到已识别的 ESP32-S3（MAC `cc:68:c7:8b:ec:74`），bootloader/分区表/app 的 esptool 写入哈希均验证通过，未全片擦除。USB 串口监视器没有读到日志；但服务器 12:13:24 收到刷后 `session.ready`，已证明这版固件启动并重连。
- 刷后尚无新的 `turn.accepted` 或语音轮次。固件状态条和大脑失败队列修复还没有按键实测；豆包错误仍需供应商可用性恢复和一轮完整真机话音来验收。没有为验收自动发起收费 API 请求。

## 09:29 隔离豆包探针（不经手表，不碰大脑会话）

- 为区分豆包服务当前不可用与设备慢上行，使用 macOS 合成的“你好，请只回复收到。”作为短测试音频，转换为 16 kHz PCM16 单声道并按 40 ms 帧节奏送给生产 Bridge 代码。Chat provider 是仅在内存中的固定 mock；没有 Feiyu/Hermes 请求或持久历史。
- 真豆包 3.08 秒 PCM / 154 个 20 ms 块在 3.105 秒内接收；返回最终 ASR；mock 大脑后，豆包替换文本合成完成，模拟 sink 收到 16 个音频帧并得到 `turn.completed`。脚本只输出是否 ASR、事件状态和帧数，不输出转写或音频；临时文件已清理。
- 这次一次真实豆包调用证明当前语音凭据及 Seeduplex ASR/替换文本 TTS 可用；不证明大肥鱼配置或实体扬声器可用。结合 09:16 真机帧跨时过长的证据，排查重点收敛到 ESP32 录音/发送调度。最新固件暂停录音期全屏动画后仍需真机验证。

## 12:29 采集计数遥测与刷后重连

- 新刷固件的 `turn.end` 携带纯数字采集统计：按键持有毫秒数、`Mic.record()` 成功请求数、麦克风回调块数、采样总数、首末回调时间跨度。Bridge 校验整数类型和上限后写 `device_capture` 日志；不记录录音、转写或密钥。需真机 PTT 后才能用这些数判断慢在录音回调还是发送队列。
- 固件 SHA-256 `3faf92ea19a39ea3b4337c5b81e17ab57e31b56e9c3d510c0f8634947b39e34f` 已通过普通分区上传校验。Bridge 在线补丁由生产源码构建，19/19 mock 通过；线上活动 `app.py` SHA-256 `63aefe1baefd7bcf188d7ca5c894454b7fa8ba02061242bb45cbc20826dd2d63`，重启后 healthz 200，仍限于 loopback。
- 12:27 Bridge 重启后设备首次 TLS/WSS 建连失败，串口记录 `BRIDGE_SOCKET_DISCONNECTED`，其后由现有连接循环重新启动并在 12:28:55 收到 `session.ready`。这说明自动重连最终恢复（约 1 分 54 秒），但不表示用户当时进行了按键测试；没有新的语音轮次，也没有新模型费用。

## 13:20 上行发送耗时遥测刷后状态

- 根据历史 10:30 轮次 4.4 秒 PCM 跨 14.952 秒到达 Bridge，检查到 ESP-IDF `esp_websocket_client_send_bin` 在固件主循环同步调用，单次写入 timeout 为 750ms。历史日志无法分辨这段时间来自麦克风回调、逐包写入阻塞还是 Wi‑Fi/TCP 网络，因此新增纯数字发送调用次数、总耗时、最大耗时、队列峰值及溢出计数，并与现有麦克风回调跨度一起上报。
- 新固件构建资源：RAM 103276/327680（31.5%）、Flash 4415625/6553600（67.4%），SHA-256 `f68435740c458a860ca2692ee33b347404da9d59af72bb2f7e8300044f706509`。ESP32-S3 普通分区上传成功，写入哈希逐段通过；Bridge 新增对应纯数值字段的限范围日志。
- 13:19:01 设备重新收到 `session.ready`，证明刷后启动并连上 Bridge。此后还没有实体按键轮次；因此慢上行的具体来源、豆包实时识别、Feiyu 返回、TTS 和扬声器都尚未通过这版真机验收。近期仍没有自动模型/API 调用。

## 13:47 临时隧道恢复后的状态

- 旧 Quick Tunnel 在 Cloudflare 侧失效（`Unauthorized: Tunnel not found`，固件所用旧域名返回 502），已在同一服务器 Bridge loopback 端口后启动替代 Quick Tunnel。更新后的固件经普通分区刷写并校验；新隧道 TLS/公网健康与 WSS Upgrade 可达。
- 服务器于 13:40:52 记录新 `session.ready`，证明 ESP32-S3 已重新连到 Bridge。13:47 复查时服务端仍未收到刷后 `turn.accepted` 或音频事件。
- 因此之前的连接失效根因已确定为 Quick Tunnel 失效；之前“录音上行过慢”和“大脑 session 错误”仍是历史不同轮次的独立问题，需新 PTT 遥测才能判断是否还存在。真实按键、麦克风、豆包、所选大脑、TTS 和扬声器仍未闭环。
