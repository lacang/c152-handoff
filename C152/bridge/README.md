# C152 Bridge 服务端

这是单独的服务，不依赖或替换 Xiaozhi。固件只连到 `/c152/v1/stream`；服务绑定 `127.0.0.1`，由现有 HTTPS 反向代理转发。它不持久化录音，单设备只允许一条会话。

## 当前代码覆盖范围

- WSS 会话启动、设备 Bearer token、协议/音频格式检查、事件号幂等、turn ID 与音频帧序号校验。
- PCM16 16 kHz 单声道 40 ms 帧，以有界队列流入 ASR adapter；没有 3 分钟硬上限，也不把整段录音写盘。
- 打断会取消当前 ASR/Hermes/TTS 协程并清空本轮待处理状态；连接关闭时也会取消。
- Hermes 使用现有 OpenAI-compatible `/v1/chat/completions` 流式接口；会话上下文只保存在内存中，断开即清除。
- TTS adapter 输出 PCM16 16 kHz 单声道字节流；Bridge 按 40 ms 分帧并按播放时钟发送，防止在设备端堆成大缓冲。
- `/healthz` 返回最小状态，不暴露凭据、内部 URL 或会话内容。

## 尚未具备的上线条件

腾讯实时 ASR 和流式 TTS adapter 已有实现，按供应商 WebSocket 协议签名；尚无真实账号凭据和在线调用证据。未配置时服务拒绝启动，不会把 mock 或占位响应伪装成可用语音。腾讯 ASR 单价、TTS 音色及账号权限需以账号控制台为准。部署还需要服务器侧确认现有 HTTPS 主机、反向代理配置、证书链、Hermes endpoint/key、每设备 token，以及 C152 的 `bridge_config.h` 主机和 CA。不得新开公网端口，也不得使用不校验证书的 TLS。

当前 Hermes adapter 调用已有聊天接口，优先消费 SSE；若服务不返回 SSE，会退化为一次性 JSON 回复并增加首字延迟。它不创建 GitHub 任务、不报告虚构进度。异步工作队列和连续聆听/VAD 尚未实现。首版范围是按键轮流对话；播放中按 A 本地立即停播并发取消，再开始新一轮。

## Provider 插件契约

环境变量格式为 `python.module:factory`。默认 `.env.example` 使用 `c152_bridge.tencent_voice:create_asr` 和 `c152_bridge.tencent_voice:create_tts`；也可以替换为其他 provider。工厂返回实现以下方法的对象：

```python
async def transcribe(pcm_frames):  # 异步输入 PCM 帧，异步 yield ASREvent("partial"|"final", text)
    ...

async def synthesize(text):       # 异步 yield 16 kHz mono PCM16 bytes
    ...
```

adapter 必须实现取消安全；不得把原始音频或密钥写普通日志。每个上行帧是 1,280 字节。`synthesize` 的数据由 Bridge 切成同样大小的 40 ms 帧，末帧不足时补静音。

## 本地运行

```sh
cd C152/bridge
python3 -m venv .venv
. .venv/bin/activate
pip install -r requirements.txt
cp .env.example bridge.env
# 写入只存在本机/服务器的真实 Hermes/腾讯密钥、设备 token、音色 ID；不要提交 bridge.env
set -a; . ./bridge.env; set +a
python -m c152_bridge.app
```

生产 unit 模板见 `c152-bridge.service.example`。部署时应创建无登录专用用户、将环境文件设为 `root:c152-bridge 0640`，先检查已有反代配置，再加独立 WSS 路径。模板只是待审查的输入，不代表已部署。
