# C152 Bridge 设备协议 v1

状态：实现合同草案，供服务端和固件共同遵循。服务地址、设备凭据、模型 key 均由部署环境注入；禁止提交到 Git。

## 组件边界

```text
C152 固件 ⇄ WSS /c152/v1/stream ⇄ C152 Bridge
                                         ├─ ASR provider（优先复用已配置语音服务；可替换 Tencent adapter）
                                         ├─ Hermes text/chat endpoint（唯一 agent）
                                         ├─ TTS provider（逐句流式）
                                         └─ GitHub task handoff（仅工作模式，异步）⇄ Codex
```

Bridge 是隔离的、无状态或仅短期会话状态的新增服务，不改 Hermes 核心处理流程。设备到服务端只开放一条加密 WSS。Bridge 绑定 `127.0.0.1`，由服务器已存在的 HTTPS 反向代理转发；部署前必须确认实际监听端口、TLS 主机名与代理配置，禁止假设公网 443 空闲或改防火墙开放新端口。

## 认证与连接

- URL：`wss://<现有TLS主机>/c152/v1/stream`。
- 设备通过握手 `Authorization: Bearer <revocable-device-token>` 认证；token 只存服务器密钥管理/权限受限的环境文件和设备 NVS，仓库只保存变量名。
- 每台设备用独立、可撤销、最小权限 token。拒绝匿名连接、过期 token、错误的 `device_id` 绑定；日志不得记录 token 或音频正文。
- 首帧客户端 JSON：

```json
{"type":"session.start","protocol":1,"device_id":"c152-main","mode":"auto","listen_mode":"ptt","audio":{"codec":"pcm_s16le","sample_rate":16000,"channels":1,"frame_ms":40}}
```

- 服务端回复 `session.ready`，包含 `session_id`、支持的模式、provider 状态和协议版本。鉴权/协议不兼容时用稳定错误码并关闭连接。

## 音频与控制消息

JSON 控制帧带 `type`、`session_id`、`turn_id`、`event_id` 和时间戳。重复 `event_id` 幂等；一条设备连接同一时刻只处理一个上行 turn。

| 方向 | 消息 | 行为 |
|---|---|---|
| 设备→Bridge | `turn.start` | 新 turn；`input_mode=ptt|vad`，16kHz mono PCM16；马上回 `turn.accepted` |
| 设备→Bridge | 二进制 PCM 帧 | 40ms/帧，即 1280 bytes；连续上传，不在设备缓存整段录音；服务端按序转给 ASR |
| 设备→Bridge | `turn.end` | PTT 松键或 VAD endpoint；结束 PCM 上行并提交 ASR。新版固件可附带 `capture_hold_ms`、`mic_record_requests`、`mic_callback_blocks`、`mic_captured_samples`、`mic_callback_span_ms`，以及 `tx_send_calls`、`tx_send_total_ms`、`tx_send_max_ms`、`tx_queue_high_water`、`tx_overflow_events` 十个非负整数诊断字段；服务端限范围记录，用于区分麦克风采集跨度与设备 WebSocket 写入阻塞/队列溢出，不包含音频或转写。没有字段时旧版协议行为不变 |
| 设备→Bridge | `turn.interrupt` | 用户抢占；立即取消当前 LLM/TTS/ASR 工作，回 `turn.cancelled` |
| 设备→Bridge | `mode.set` | `auto|work|companion`；模式切换不重连、不混用短期上下文 |
| 设备→Bridge | `listen.mode.set` | `ptt|continuous`；continuous 只能由用户显式开启，默认 ptt |
| Bridge→设备 | `asr.partial/final` | 增量/最终转写文本及 turn id；设备可显示 partial |
| Bridge→设备 | `assistant.text.delta` | Hermes SSE 增量文本；首句/句界可交给 TTS |
| Bridge→设备 | `assistant.ack` | ASR 最终文本可用后的快速、低承诺确认；带 `turn_id`，不可宣称任务已启动 |
| Bridge→设备 | `tts.start/end` | 播放元数据、音频格式、句子序号；音频段与文本句子对应 |
| Bridge→设备 | 二进制 TTS 帧 | 16kHz mono PCM16，40ms/帧；不得跨 turn 拼接 |
| Bridge→设备 | `work.accepted` | 已入后台 job 队列，带 `job_id`、简短任务摘要和初始状态；须发生在慢工具调用之前 |
| Bridge→设备 | `work.progress/completed/blocked` | 只转发真实 job 状态；可播放简短更新，报告完成摘要或阻塞 |
| 设备→Bridge | `work.cancel` | 用户明确取消某个后台 job；普通新聊天或打断播报不取消 job |
| Bridge→设备 | `turn.completed/error` | 完成或错误码；错误消息需有可读提示和可恢复标志 |

二进制帧 header 固定 21 bytes：`kind:uint8`（1=上行 PCM，2=下行 TTS PCM）+ `turn_id:UUID16` + `seq:uint32_be`，其后是 PCM payload。每 turn 的 seq 从 0 单调递增；发现旧 turn、缺帧、越界或无效格式时拒绝/取消该 turn 并记录脱敏诊断。

## 轮次状态机和优先级

```text
IDLE → CAPTURING → ASR_FINAL → HERMES_STREAM → TTS_STREAM → IDLE
                       ↘ error/timeout → IDLE
任意阶段 + 用户开口/按键 → 本地立即静音 → INTERRUPTING → 新 turn/IDLE
```

- PTT：A 按下先在设备端静音/停止扬声器并发 `turn.interrupt`（若有旧轮次），随后 `turn.start`；松开即发 `turn.end`。时长无应用硬上限，内存与网络由流式处理，不缓存整段。
- 常开聆听：默认关闭；开启期间屏幕持续显示麦克风标识。本地 VAD 做静音门控，只上传语音片段；用户说话触发新轮次，并可打断播报。按键关麦立即生效。
- 任何 `turn.interrupt` 之后，Bridge 取消 LLM 请求和 TTS socket，丢弃相同 turn 的在途输出；设备按 turn id 丢弃迟到帧。不能等待云端确认后再静音。
- 首版半双工。ASR 采集时不播放 TTS，TTS 播放时本地 VAD/按键可抢占；不宣称全双工或回声消除。

## 两种对话模式

- `work`：Bridge 将最终识别文本送现有 Hermes endpoint；上下文沿用 Hermes session。只有明确工程/项目请求才可触发任务动作。Hermes 可用已有 GitHub Issue/PR 协作机制异步交给 Codex；C152 立即播报“已创建/已领取”等真实确认，后续按 GitHub/任务状态事件播报进展。Codex 不伪装成同步语音 API。
- `companion`：使用 Hermes 陪伴策略和单独短期上下文，不创建 Issue/PR、不写项目状态、不声称后台执行任务。
- `auto`：分类器基于部分转写/意图选择 work 或 companion；低置信或具有外部副作用的请求要先确认。用户手动切模式后保持锁定，直到明确恢复 auto。
- 允许的表现元数据仅包含白名单 mood/scene/action ID；不能通过模型文本伪造 `hermes.status`。

## 快速回应与后台 job

- ASR 有最终转写后，Bridge 应尽快发一条低承诺的 `assistant.ack` / 短 TTS 确认（目标 p95 < 1 秒，实际需测量）。纯聊天直接进入回复生成，不播放固定“我去处理”模板。
- 对确定的工作请求，先用转写生成可核对的短任务摘要；后台队列返回 `job_id` 后，发送 `work.accepted` 并播报“收到，我先查/处理 XXX”，再启动耗时 Hermes 工具调用。若无法入队，必须说“未启动”，不能说“我去做了”。
- 后台 job 与当前语音 turn 解耦；TTS 打断只停声音。只有 `work.cancel(job_id)` 才取消任务。
- 后台任务应将阶段状态事件转成 `work.progress`；没有真实阶段证据时只报告处理中。完成/阻塞事件回到同一个设备 account/session。设备断开时可在服务器短期保留状态事件，但不要持久化录音。
- 用户可在后台任务运行期间继续 companion 对话；工作上下文与 companion 短期上下文隔离。工作进展播报遇到麦克风活跃或用户播放另一个回复时排队，不覆盖用户输入。
- 若现有 Hermes 端点会同步等待工具完成，Bridge 必须使用后台 worker 承载 HTTP 流程并在工具请求前先入队/确认；若无法获取真实进度，不得编造。

## 会话、取消和错误恢复

- Hermes 输出用 SSE 或现有可取消流式接口；Bridge 每个 turn 维护一个取消 token。先核验 endpoint 是否支持流式响应和客户端断开取消；若不支持，adapter 要显式标明缓冲/延迟限制，不得把整段返回伪装成流式。
- provider 长连接失败时发 `error`，保留消息文本但不虚报语音完成。最多一次有界重连只用于尚未发送音频的连接；音频上传中断后不自动重放整段录音。
- 设备网络重连不自动补发录音；由用户重新按键发起新 turn。
- 服务端对每设备限制并发和帧率；拒绝超额请求。限制依据运行资源设安全值并可配置，不限制单段 15 秒。
- `/healthz` 只报告进程与依赖健康，不泄露密钥、内部 URL 或用户内容。

## 安全、部署和回滚

- 只增加 `c152-bridge` 隔离服务与独立 systemd unit；应用监听 localhost。复用现有 HTTPS 入口的独立路径。
- 先记录端口/资源/代理当前状态；配置先写 staging include，执行代理语法检查后再 reload；不重启 Hermes 主服务、不改主配置、不开新公网端口、不新增服务器规格。
- 语音 provider 凭据、Hermes key 和设备 token 通过服务器环境注入；权限最小、可撤销、日志脱敏。
- 部署前备份本次新增文件和代理 include。回滚：停用/停止 `c152-bridge` unit，移除本次 include 并恢复备份，再做代理语法检查并 reload。禁止影响主 Hermes 进程。
- 若无可用 TLS 主机名/证书或现有 proxy 无法安全挂载 WSS 路径，停止公网发布并报告精确缺口；不通过自签证书、直开公网端口或改防火墙绕过。

## 端到端验收门槛

1. 无付费 provider 的 mock E2E：40ms PCM 帧上行、模拟 partial/final ASR、Hermes stream、TTS chunk 下行、文字与声音 turn ID 对齐。
2. 中断：播放中打断，服务端确认取消，旧 turn 音频无一帧在中断后播放；新 turn 正常开始。
3. 工作/陪伴路由：work 走 Hermes；Codex 任务只能异步通过 GitHub；companion 不改 GitHub/项目状态；auto 低置信走澄清。
4. 长轮次和断网：至少连续采集 3 分钟以上而不在设备 RAM 中累积整段音频；断网明确失败，不自动补发，不丢失用户看到的状态。
5. continuous：默认关闭；开启/关闭时麦克风指示和 VAD 门控一致；关麦后无音频上行；用户 speech 可以打断 TTS。
6. 部署：token 鉴权拒绝/通过、localhost bind、HTTPS/WSS route、health check、日志脱敏、配置验证、回滚演练。
7. 真实语音 provider E2E 只在现有账户已开通或所有者另行提供预算/授权后做；分别报告每步首包延迟、总延迟、实际账单用量。禁止擅自打开后付费或购买资源包。

模拟/构建/服务器 health check 不等于 C152 真机体验验收。真机验收需要设备上确认录音、打断、播放、常开关麦和离线提示。
