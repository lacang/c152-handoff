#!/usr/bin/env python3
"""C152 一期 · 服务端「纯文字信封」协议契约校验（本地 stub，不连生产服务）

验证目标（对应《实施清单》改动 2/3）：
  服务端在「纯文字回复」模式下，对设备发出的一条文字请求，回复必须是
  JSON 文本帧，含 type=tts / state=sentence_start 且带非空 text 字段；
  全程零二进制（音频）帧。

角色：
  - stub 服务端 = 模拟改完后的小智服务端：按 sendAudioHandle.py 的真实信封
    send_stt_message → send_tts_message 逐条下发（stt → tts start →
    sentence_start(全文) → tts stop），不发任何音频帧。
  - 客户端      = 模拟 C152 设备：先发一条文字请求（listen stop + 文本），
    再收回复并断言「有 text、无二进制帧」。

信封来源（xinnan-tech/xiaozhi-esp32-server @ 242a7019）：
  sendAudioHandle.py:341-343  ->  {"type":"stt","text":...,"session_id":...}
  sendAudioHandle.py:344      ->  {"type":"tts","state":"start",...}
  sendAudioHandle.py:282-315  ->  {"type":"tts","state":"sentence_start",...,"text":...}
                                  {"type":"tts","state":"stop",...}

用法：python3 verify_server_text_envelope.py
退出码：0=通过；1=未通过；2=运行错误
"""
import asyncio
import json

import websockets

HOST = "127.0.0.1"
PORT = 18765  # 本地临时端口，不碰生产服务
SESSION_ID = "test-session-0001"
REPLY_TEXT = "已收到，两分钟内回复你。"


async def stub_server_handler(ws):
    """模拟改完后的小智服务端：纯文字信封，零音频帧。"""
    # 等设备发一条文字请求（listen stop + 文本）
    req = await ws.recv()
    if isinstance(req, bytes):
        req = req.decode("utf-8", errors="replace")
    data = json.loads(req)
    user_text = data.get("text", "")

    # 1. stt 回显（对应 sendAudioHandle.py:341-343 send_stt_message）
    await ws.send(json.dumps({"type": "stt", "text": user_text, "session_id": SESSION_ID}))
    # 2. tts start（对应 sendAudioHandle.py:344 send_tts_message(conn,"start")）
    await ws.send(json.dumps({"type": "tts", "state": "start", "session_id": SESSION_ID}))
    # 3. sentence_start 带回复全文（对应 sendAudioHandle.py:286-288）
    await ws.send(json.dumps({
        "type": "tts",
        "state": "sentence_start",
        "session_id": SESSION_ID,
        "text": REPLY_TEXT,
    }))
    # 4. tts stop（对应 sendAudioHandle.py:314-315）
    await ws.send(json.dumps({"type": "tts", "state": "stop", "session_id": SESSION_ID}))


async def run():
    server = await websockets.serve(stub_server_handler, HOST, PORT)
    try:
        async with websockets.connect(f"ws://{HOST}:{PORT}") as ws:
            # 设备侧：发一条文字请求（模拟 PTT 松开发送后的 listen stop）
            await ws.send(json.dumps({
                "type": "listen",
                "state": "stop",
                "text": "帮我看看明天天气",
            }))

            received_text = []   # 收到的 JSON 文本帧
            binary_count = 0     # 收到的二进制（音频）帧计数

            # 收到 stop 帧即认为本轮回复结束；最多等 5 秒
            for _ in range(10):
                msg = await asyncio.wait_for(ws.recv(), timeout=5)
                if isinstance(msg, bytes):
                    binary_count += 1
                    continue
                received_text.append(json.loads(msg))
                if received_text[-1].get("type") == "tts" and received_text[-1].get("state") == "stop":
                    break
    finally:
        server.close()
        await server.wait_closed()

    # ---- 断言 ----
    print("=" * 70)
    print("收到文本帧（按序）：")
    for m in received_text:
        print(f"  {json.dumps(m, ensure_ascii=False)}")
    print("-" * 70)
    print(f"二进制帧数量        : {binary_count}")

    stt_types = [m.get("type") for m in received_text]
    tts_states = [m.get("state") for m in received_text if m.get("type") == "tts"]

    sentence_start_msgs = [
        m for m in received_text
        if m.get("type") == "tts" and m.get("state") == "sentence_start"
    ]

    checks = []
    # 1. 有 sentence_start 且带非空 text
    has_text = bool(sentence_start_msgs) and bool(sentence_start_msgs[0].get("text"))
    checks.append(("存在 sentence_start 且 text 非空", has_text))
    # 2. 零二进制帧
    checks.append(("零二进制（音频）帧", binary_count == 0))
    # 3. 顺序：stt 先于 tts start 先于 sentence_start 先于 stop
    order_ok = ("stt" in stt_types and tts_states[:3] == ["start", "sentence_start", "stop"])
    checks.append(("信封顺序 stt→start→sentence_start→stop", order_ok))

    all_ok = all(ok for _, ok in checks)
    print("-" * 70)
    for name, ok in checks:
        print(f"  [{'通过' if ok else '失败'}] {name}")
    print("=" * 70)
    print("结论: 通过 —— 有 text 字段、无二进制音频帧" if all_ok else "结论: 未通过")
    return 0 if all_ok else 1


if __name__ == "__main__":
    import sys
    sys.exit(asyncio.run(run()))
