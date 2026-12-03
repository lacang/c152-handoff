# C152 真机 WSS 握手记录（2026-12-02）

## 已确认

- 设备通过 USB 串口枚举为 `/dev/cu.usbmodem14201`，芯片识别为 ESP32-S3，板型 ID 为 30。
- 固件原先没有任何 SNTP/系统时间同步逻辑。串口显示 Wi-Fi 状态 `6 → 0 → 3`，随后启动 WSS，但没有连接成功标志。
- 加入 SNTP 同步后，设备会显示 `BRIDGE_TIME_SYNC_START`、`BRIDGE_TIME_SYNC_READY`，说明联网时间已取得。
- 时间同步后的首个固件版本在 TLS 握手阶段反复触发 `Stack canary watchpoint triggered (websocket_task)`。用该版本 ELF 解码回溯，栈顶位于 MbedTLS SHA-512/GDMA 握手路径；因此将 WebSocket 工作栈显式设为 12288 字节。
- 第二个候选固件编译成功，平台报告 RAM 99300/327680 字节、Flash 4412469/6553600 字节。固件二进制 SHA-256：`bff019716fbbc5519043d6ac3b5d3227f378d4c9d26b5b257030253c12f943e2`。
- 已经刷入设备；esptool 对镜像写入哈希校验通过。只擦写引导、分区表、OTA 元数据及应用区域，未执行整片擦除，NVS 配网分区未擦除。
- 刷写后串口按顺序报告：`BRIDGE_WIFI status=3`、`BRIDGE_TIME_SYNC_READY`、`BRIDGE_SOCKET_START`、`BRIDGE_SOCKET_CONNECTED`、`BRIDGE_SESSION_READY`。捕获窗口内未出现 Guru Meditation。
- 同时在服务器看到本地 Bridge `127.0.0.1:8765` 有已建立连接；`c152-bridge` 为 active。公网健康入口返回 HTTP 200。
- 后续观测到临时公网健康入口短暂返回 502，设备断开后未在观察窗口内恢复。加入客户端连接超时回收（20 秒）和 5 秒退避后，串口证实设备在不重新刷机/拔插时执行 `BRIDGE_SOCKET_RECYCLE`，随后重新收到 `BRIDGE_SOCKET_CONNECTED`、`BRIDGE_SESSION_READY`。
- 在设备已就绪时重启了一次专用 `c152-bridge` 服务，串口先报告 `BRIDGE_SOCKET_DISCONNECTED`，随后自行 `BRIDGE_SOCKET_CONNECTED`、`BRIDGE_SESSION_READY`。这验证了服务重启后的恢复；尚未验证任意长时间网络故障后的恢复。

## 仍未验收

- `session.ready` 证明设备已完成 WSS 与 Bridge 协议会话，不证明豆包实时语音已启动，也不证明任一工作台能回复。
- 尚无按键/PTT 录音、设备上行 PCM、豆包 ASR/模型回复、下行语音及扬声器播放的端到端证据。
- 服务器 nginx 当前为 failed；Cloudflare quick tunnel 属临时入口，不能视为稳定生产接入。
- 编译警告仍包含 ArduinoJson `StaticJsonDocument` 弃用提示；不影响本次构建成功，但应另行清理。

## 本次变更

- `C152/greenfield/src/bridge_client.cpp`：Wi-Fi 连通后先通过 SNTP 校准系统时间，再创建 WSS 客户端；WebSocket 客户端任务栈增至 12288 字节；增加不包含凭据的时间同步诊断标记。
- `C152/greenfield/src/bridge_client.cpp`：连接/重连持续超时后，在主循环回收 WebSocket 客户端并按 5 秒退避重建；首次断开时间只记录一次，避免重试事件不断重置超时。
- 最新刷入的固件 SHA-256：`116836770427bc7010d90054ea8e1b6a7013ce3212e5fc9a78a27e82cc0041d1`。
- 生产操作：本轮用 `sudo -n systemctl restart c152-bridge` 重启专用 Bridge 共 3 次，用于清理复位后的设备会话占位及验证服务恢复；每次服务均恢复为 active，最终设备重新收到 `BRIDGE_SESSION_READY`。未改 Nginx、端口、防火墙、隧道配置或服务器凭据。
- 本记录不包含 Wi-Fi 密码、设备令牌或 API 凭据。

## 本地隔离模拟验收（2026-12-02）

- 在 `/tmp` 临时虚拟环境中使用假豆包与假聊天后端运行一轮完整 Bridge 协议，不调用真实语音或大模型 API，不产生用量费用。
- 模拟输入：有效 `turn.start`、一帧 40 ms PCM16 上行、`turn.end`；假语音服务返回最终识别文本、工具调用、文本回复和 24 kHz PCM 输出。
- 观测事件：`session.ready → turn.accepted → asr.final → assistant.ack → assistant.text.delta → tts.start → tts.end → turn.completed`；工具结果的 `call_id` 匹配；下行输出为两帧 16 kHz PCM16，每帧 40 ms；对应对话历史写入当前大脑独立上下文。
- 验证结果：`MOCK_E2E_OK`；Python 文件语法编译和 `git diff --check` 通过。
- 已将该模拟验收固化为 `C152/bridge/tests/test_mock_e2e.py`；使用隔离环境执行 `python -m unittest discover -s C152/bridge/tests -v`，3 项测试通过，覆盖 Bridge 音频路由、豆包 Realtime 事件字段和旧轮次迟到音频隔离。运行方式已补入 Bridge README。
- 证据边界：这是 Bridge/协议模拟，不证明真实豆包账号调用、真实工作台服务、固件物理按键/麦克风采集、设备扬声器播放或用户听感可用。服务端截至记录时仍只有 `session.ready`，没有真实 `turn.start` 事件。

## 当前运行配置复核

- 当前重新构建的固件成功，RAM 99324/327680 字节、Flash 4412789/6553600 字节；固件 SHA-256 仍为 `116836770427bc7010d90054ea8e1b6a7013ce3212e5fc9a78a27e82cc0041d1`，与本记录的刷入版本一致。
- 服务器 `c152-bridge` 当前为 active，设备 TCP/WSS 会话仍在；服务器进程环境仅核对变量是否存在，没有读取或输出变量值：豆包 API Key 存在，大肥鱼网关配置存在且 TCP 可达，Hermes 和日常陪伴的服务配置缺失。因此现阶段只能确认大肥鱼路由具备配置入口；不能确认已通过真实语音调用，也不能确认其他两个模式可用。
- 服务器运行目录为 `/opt/c152-bridge`，部署中的 `app.py` SHA-256 与工作区当前 `app.py` 不同。未做服务器文件覆盖或服务重启；部署版本需要单独审查和同步，避免把本地模拟结果误当成线上代码验收。
- 进一步核对部署源码确认其也包含 `FeiyuGatewayChat` 与 `FEIYU_GATEWAY_URL` 路由；该变量在运行进程中存在，网关 TCP 可达。容器脚本回退路径 `/opt/data/scripts/dsh_bridge.sh` 在宿主机不存在，但当前部署不依赖回退路径。TCP 可达仍不代表网关已通过真实对话请求。
- 源码哈希（仅用于版本识别）：仓库提交 `3273154` 内 `app.py` 为 `cd3db8c4…bc0019`；当前本地工作区为 `6b37cdf0…bd93d1`；服务器部署版为 `1a75bba4…b1151f`。生产部署与本地脏工作区均需独立审查后再同步。
- 最新 10 分钟服务器日志有 `session.ready`，没有 `turn.start`、ASR 或 TTS 事件。真实按键、麦克风、豆包请求和扬声器链路仍待真机操作验收。
- 固件输入映射已核到当前 M5Unified 依赖源码：M5StopWatch 的 `BtnA` 对应 GPIO2、`BtnB` 对应 GPIO1；页面处在语音页时 A 按下启动普通 PTT、松开提交，B 按下启动长语音、松开提交。键输入在 `C152/greenfield/src/main.cpp:604-650`。没有串口按键日志或服务器 `turn.start`，因此只能确认代码映射，不能确认真机物理键已触发。


## 13:40 临时隧道失效后的恢复（北京时间）

- 旧 Quick Tunnel 的 Cloudflare 日志连续返回 `Unauthorized: Tunnel not found`，固件旧域名公网探测为 HTTP 502；Bridge 本地 `/healthz` 仍正常。这解释了设备重新连接时失败，不是豆包/大脑语音请求故障。
- 在同一服务器、同一 loopback Bridge 后启动替代 Quick Tunnel；公网 TLS 校验通过，健康页 HTTP 200，WSS Upgrade 返回 101。未开放入站端口。
- 固件主机更新为新临时域名后重新普通分区刷写，设备串口报告 `BRIDGE_SOCKET_CONNECTED`、`BRIDGE_SESSION_READY`；服务器 13:40:52 记录 `device_event name=session.ready`。
- 此次只证明传输及 Bridge 会话恢复。没有按键/PTT、真实音频、大脑、TTS 或扬声器事件；尚不能称为语音可用。Quick Tunnel 不保证持久，若其停止/重建，新域名仍需同步到固件。

## 21:18 腾讯云直连 WSS 修复（北京时间）

- 复现：手表所在局域网直连临时 Cloudflare 域名的 TLS 握手超时；同网环境访问腾讯云 HTTPS 可达。服务器端公网 WSS 探针可完成握手，说明 Bridge 本身正常。
- 入口调整：保留 SSH 22，将 `ssh.socket` 原有 443 监听移除；22 的外部新 SSH 连接通过验证。Nginx 在原有 443 上启用专用 TLS 站点，反代到 `127.0.0.1:8765`；443 原防火墙规则未变，未新增公网端口。80 不承载语音。
- TLS：服务器 IP SAN 证书由项目专用 CA 签发。CA/叶子私钥仅在服务器 `/etc/c152-bridge/tls/`，0600；固件只包含 CA 公钥。叶证书有效期 365 天。Nginx 健康与公网 WSS Upgrade 已从手表所在局域网验证。
- 首次直连固件返回 MbedTLS `-0x2700`。查 Espressif 官方错误定义确认是 X.509 证书校验失败；ESP-IDF FAQ 记载了 IP URL 的 CN 比较问题。固件只跳过 IP/CN 名称比较，仍通过专用 CA 校验证书链；未关闭证书验证。
- 固件 SHA-256：`21b215a4096ea2f6efa54dd478e0270e3b0efada5f191c7f43ef8b1943c95c78`；刷写校验通过。21:32:50 Bridge 收到设备 `session.ready`。
- 证据边界：本轮只验证 TLS/WSS 和应用会话握手；该版本刷写后的按键录音、豆包 ASR、工作台回复、回传音频与扬声器播放仍需真机 PTT 验收。
