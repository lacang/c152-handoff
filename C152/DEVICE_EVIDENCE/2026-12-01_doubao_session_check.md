# 豆包实时语音会话检查

日期：2026-12-01

## 检查结果

- 豆包 API Key 保存在服务器 `/etc/c152-bridge/doubao.env`，属主 `root:root`，权限 `0600`。本文不记录密钥值。
- `wss://openspeech.bytedance.com/api/v3/duplex/realtime/dialogue` 的 WebSocket 握手返回 `101`。
- Seeduplex 模型 `1.2.6.1` 的最小 `session.create`（16 kHz 输入、24 kHz PCM16 输出、默认女声 ID、`ask_selected_brain` 函数定义）收到 `session.created`。
- 会话随后关闭；没有发送音频、没有发起回复生成。文本配置可能产生少量 Token 用量；没有产生音频 Token。
- 这只验证鉴权和会话配置，不代表识别、后端路由、语音合成或设备播放已通过。

## 部署阻塞

- 固件 Bridge 主机仍为占位值，CA 为空。
- Nginx 配置语法通过，但 systemd 状态为 failed；443 由 SSH 占用。
- 现有 Cloudflare Quick Tunnel 主机在本机和服务器均无法解析，不能作为设备 WSS 入口。
- 尚未部署 Bridge、上传音频、调用任何对话大脑、烧录或真机验收。

## 费用口径

Seeduplex 3.0 按输入/输出语音与文本 Token 计费。此次只创建最小会话后关闭，未上传音频或生成回复。正式联调应先采用短语音、短回复，并检查豆包控制台的用量与账单。
