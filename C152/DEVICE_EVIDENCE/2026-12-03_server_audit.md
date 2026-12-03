# C152 服务器侧只读协查回执

日期：2026-12-03（北京时间，UTC+8）
范围：生产 Bridge、Feiyu 网关和语音轮次 `8b5c6925-2ec6-6dcf-ddf3-ebdeb3ea6121`

## 核查边界

服务器协作者只读检查了 journal、systemd 服务定义、源码及环境变量键名；没有读取或回传语音转写、密钥值，没有改配置、重启服务或发起付费模型调用。此前误启动的 `xiaozhi-server` 已停止并恢复原状；C152 实际不依赖 Xiaozhi。

## 生产服务与实际路由

- 语音入口为 `c152-bridge.service`，协查确认该进程自 00:39:42 起运行；`c152-feiyu-gateway.service` 也处于 active。
- 02:04 的真机轮次实际路由为 `feiyu`（大肥鱼），经过 `FeiyuGatewayChat` 和 `c152-feiyu-gateway`（容器内 8650 端口）。证据是 Bridge 进程只注入 `FEIYU_GATEWAY_URL`，本轮最终确实收到大脑/TTS 回复。
- Hermes 的 `HERMES_*` 与日常陪伴的 `HUNYUAN_*` 环境变量未注入生产 Bridge；这两种模式当前未启用，切换过去会报告未配置。配置源码中虽然有对应 provider 映射，不代表生产凭据与链路已经接通。
- 源码中的映射为：`hermes → OpenAIChat(HERMES)`、`companion → OpenAIChat(HUNYUAN)`、`feiyu → FeiyuGatewayChat`（失败时回退 `DSHHeadlessChat`）。会话记忆按 `(device_id, model, mode)` 存入 SQLite `conversation_memory`，隔离设计尚未经过三模式交叉真机验收。

## 02:04 真机轮次证据

- 设备会话建立后收到 `turn.accepted`；录音约 2.946 秒，31 次录音请求/回调、49,600 个样本。
- 上行发送 5 批，总耗时 280 毫秒、单批最大 61 毫秒；无队列溢出。
- `asr.final` 至 `tts.start` 为 6.352 秒。现有日志没有 `brain_answer` 阶段计时，无法继续拆分 ASR 关闭、大脑生成、TTS 建连及首包耗时。
- 设备上报 `speaker_started`、`speaker_drained`；接收队列无丢帧/协议错误。Bridge 依次记录 `tts.end`、`turn.completed`；用户确认现场听到了回复。

## 尚未验收及建议

1. 三模式独立路由、上下文隔离和切换后的真实回复：仅大肥鱼本轮有真机证据，Hermes 与日常陪伴未接生产配置。
2. 6.352 秒回复准备延迟：建议在 `brain_answer` 与各子阶段增加只记录耗时/错误类别的脱敏计时日志，再以明确授权的短轮次分析；不要记录语音、文本或密钥。
3. 多轮上下文、用户插话取消、迟到音频、快速切换及后台消息不抢播：源码有取消/序号/队列保护，但都没有完整真机验收证据。
4. 若接通 Hermes 或日常陪伴，需要先确认 key 来源、服务访问方式、模型费用、最小权限、备份与回滚；生产配置变更和付费探针须另行批准。

## 当前结论

C152 到大肥鱼的基础语音收发已经完成至少一轮真机闭环；服务端当前没有已证实的阻断项。服务器侧下一步重点是补脱敏阶段耗时、确认 provider 状态，并在批准后逐个接通 Hermes 与日常陪伴。全双工、多脑切换与长期稳定性仍未验收。
