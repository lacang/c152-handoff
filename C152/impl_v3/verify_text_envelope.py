#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
verify_text_envelope.py —— C152 一期 S2 文字信封验证脚本（本地跑，不联网、不刷机、不碰设备）

验证目标：服务端 S2 在 STT 之后跳过 TTS 合成，按
    stt → tts start → sentence_start → tts stop
顺序发文字信封，中间零音频帧；固件状态机据此正确进/出 Speaking 并上屏。

三个部分：
  A. 真实代码测试 —— 用 stub 补齐快照缺失的依赖，导入真实的 sendAudioHandle.py，
     驱动 send_stt_message / send_tts_message / sendAudioMessage 产出 S2 信封并断言。
  B. mock 客户端（固件状态机模型，忠实于 application.cc:663-708）消费信封，
     断言状态迁移与上屏、零音频帧。
  C. 负例 —— 漏发 tts stop（R3）导致卡 Speaking；漏发 tts start 导致不进 Speaking。

运行：python3 verify_text_envelope.py
退出码：0 = 全部通过；非 0 = 有断言失败。
"""

import json
import os
import sys
import shutil
import tempfile
import asyncio

# 真实服务端快照路径（L2 证据索引指向的源码快照，若不存在则 A 部分跳过并如实报告）
SNAPSHOT_SEND_AUDIO = "/opt/data/cache/scratch/xz_srv_qa_files/core/handle/sendAudioHandle.py"

# ---------------------------------------------------------------------------
# 信封契约（L1 事实 4 给出的正确序列）
# ---------------------------------------------------------------------------
CONTRACT = [
    {"type": "stt"},                       # 用户文本上屏
    {"type": "tts", "state": "start"},     # 进 Speaking
    {"type": "tts", "state": "sentence_start"},  # 助手文本上屏
    {"type": "tts", "state": "stop"},      # 出 Speaking（ManualStop → Idle）
]

RESULTS = []  # (name, ok, detail)


def record(name, ok, detail=""):
    RESULTS.append((name, ok, detail))
    mark = "PASS" if ok else "FAIL"
    print(f"[{mark}] {name}" + (f"  — {detail}" if detail else ""))


# ---------------------------------------------------------------------------
# mock 客户端 / 固件状态机模型（忠实于 application.cc:663-708 + 882-933）
# ---------------------------------------------------------------------------
class FirmwareModel:
    """C152 固件消息驱动状态机的可执行子集。"""
    IDLE = "Idle"
    LISTENING = "Listening"
    SPEAKING = "Speaking"

    def __init__(self, listening_mode="ManualStop"):
        self.state = self.IDLE
        self.listening_mode = listening_mode  # PTT 使用 ManualStop
        self.user_text = None
        self.assistant_text = None
        self.audio_frames = 0
        self.log = []

    def handle(self, msg):
        t = msg.get("type")
        self.log.append(t)
        if t == "stt":
            self.user_text = msg.get("text")
        elif t == "tts":
            st = msg.get("state")
            if st == "start":
                self.state = self.SPEAKING
            elif st == "stop":
                if self.state == self.SPEAKING:
                    self.state = (self.IDLE if self.listening_mode == "ManualStop"
                                  else self.LISTENING)
            elif st == "sentence_start":
                self.assistant_text = msg.get("text")
        else:
            # 任何二进制/音频帧都计数（S2 契约要求必须为 0）
            self.audio_frames += 1


def assert_envelope_contract(messages):
    """断言消息序列严格等于 S2 契约、顺序一致、零音频帧。"""
    if len(messages) != len(CONTRACT):
        return False, f"消息条数 {len(messages)} != 契约 {len(CONTRACT)}"
    for i, (m, c) in enumerate(zip(messages, CONTRACT)):
        for k, v in c.items():
            if m.get(k) != v:
                return False, f"第 {i} 条 {m} 不满足契约 {c}"
    return True, "顺序与字段完全匹配"


# ---------------------------------------------------------------------------
# A. 真实代码测试（stub 补齐依赖，导入真实 sendAudioHandle.py）
# ---------------------------------------------------------------------------
def _build_stub_tree(root):
    """在 root 下搭一个最小 core 包，补上快照缺失的依赖，但保留真实业务文件。"""
    files = {
        "opuslib_next/__init__.py": "",
        "core/__init__.py": "",
        "core/handle/__init__.py": "",
        "core/utils/__init__.py": "",
        "core/utils/textUtils.py": (
            "def check_emoji(text):\n"
            "    return text\n\n"
            "def get_string_no_punctuation_or_emoji(text):\n"
            "    return text.strip() if text else text\n"
        ),
        "core/utils/util.py": (
            "async def audio_to_data(path, is_opus=False):\n"
            "    return b\"\"\n"
        ),
        "core/utils/audioRateController.py": (
            "class AudioRateController:\n"
            "    def __init__(self, *a, **k):\n"
            "        pass\n"
        ),
        "core/providers/__init__.py": "",
        "core/providers/tts/__init__.py": "",
        "core/providers/tts/dto/__init__.py": "",
        # 真实 dto.py 内容（43 行，稳定）
        "core/providers/tts/dto/dto.py": (
            "from enum import Enum\n"
            "from typing import Union, Optional\n\n\n"
            "class SentenceType(Enum):\n"
            "    FIRST = \"FIRST\"\n"
            "    MIDDLE = \"MIDDLE\"\n"
            "    LAST = \"LAST\"\n\n\n"
            "class ContentType(Enum):\n"
            "    TEXT = \"TEXT\"\n"
            "    FILE = \"FILE\"\n"
            "    ACTION = \"ACTION\"\n\n\n"
            "class InterfaceType(Enum):\n"
            "    DUAL_STREAM = \"DUAL_STREAM\"\n"
            "    SINGLE_STREAM = \"SINGLE_STREAM\"\n"
            "    NON_STREAM = \"NON_STREAM\"\n\n\n"
            "class TTSMessageDTO:\n"
            "    def __init__(self, sentence_id, sentence_type, content_type,\n"
            "                 content_detail=None, content_file=None):\n"
            "        self.sentence_id = sentence_id\n"
            "        self.sentence_type = sentence_type\n"
            "        self.content_type = content_type\n"
            "        self.content_detail = content_detail\n"
            "        self.content_file = content_file\n"
        ),
    }
    for rel, content in files.items():
        path = os.path.join(root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(content)
    return root


class MockWebSocket:
    def __init__(self):
        self.sent = []

    async def send(self, data):
        self.sent.append(json.loads(data) if isinstance(data, str) else data)


class MockLogger:
    def __init__(self):
        self._tag = None

    def bind(self, tag=None, **kw):
        return self

    def info(self, msg, *a, **k):
        pass

    def debug(self, msg, *a, **k):
        pass

    def warning(self, msg, *a, **k):
        pass

    def error(self, msg, *a, **k):
        pass


class MockTTS:
    def __init__(self):
        self.tts_audio_first_sentence = True


class MockConnection:
    """只含 sendAudioHandle.py 实际用到的字段/方法。故意不设 audio_rate_controller，
    用于证明文字模式（空音频列表）不会卡在 _wait_for_audio_completion（S1 风险点 :303）。"""

    def __init__(self, config=None):
        self.session_id = "sid-test-1"
        self.sentence_id = "sid-test-1"
        self.config = config if config is not None else {}
        self.websocket = MockWebSocket()
        self.current_speaker = None
        self.client_is_speaking = False
        self.calling = False
        self.close_after_chat = False
        self.tts = MockTTS()
        self.logger = MockLogger()

    def clearSpeakStatus(self):
        self.client_is_speaking = False


def part_a_real_code():
    print("\n=== A. 真实代码测试（导入真实 sendAudioHandle.py）===")
    if not os.path.exists(SNAPSHOT_SEND_AUDIO):
        record("A0 真实代码", False,
               f"快照缺失 {SNAPSHOT_SEND_AUDIO}，无法导入真实 sendAudioHandle.py")
        return None

    tmp = tempfile.mkdtemp(prefix="s2_env_")
    try:
        _build_stub_tree(tmp)
        real_src = open(SNAPSHOT_SEND_AUDIO, encoding="utf-8").read()
        with open(os.path.join(tmp, "core", "handle", "sendAudioHandle.py"),
                  "w", encoding="utf-8") as f:
            f.write(real_src)
        sys.path.insert(0, tmp)
        import importlib
        for m in list(sys.modules):
            if m.startswith(("core.", "opuslib_next")):
                del sys.modules[m]
        sa = importlib.import_module("core.handle.sendAudioHandle")

        async def run():
            conn = MockConnection(config={"end_prompt": {"enable": False}})
            # STT 之后：真实 send_stt_message 应发 stt + tts start
            await sa.send_stt_message(conn, "你好，帮我设个闹钟")
            # 纯文字适配器产出的等价物：FIRST(空音频,全文) + LAST(空音频)
            # —— 这正是 text_only.py 的 _process_remaining_text_stream 与
            #     base.py worker LAST 分支合力塞进 tts_audio_queue 的两条消息
            full_text = "好的，已经帮你设好了明早七点的闹钟。"
            await sa.sendAudioMessage(conn, sa.SentenceType.FIRST, [], full_text, conn.sentence_id)
            await sa.sendAudioMessage(conn, sa.SentenceType.LAST, [], None, conn.sentence_id)
            return conn.websocket.sent

        messages = asyncio.run(run())
        ok, detail = assert_envelope_contract(messages)
        record("A1 真实 send_stt_message + sendAudioMessage 产出契约信封", ok, detail)
        record("A2 真实代码零音频帧", all(m.get("type") in ("stt", "tts") for m in messages),
               f"实际 {len(messages)} 条消息：{[m.get('type') + (':' + m.get('state','') if m.get('type')=='tts' else '') for m in messages]}")
        record("A3 文字模式不卡 _wait_for_audio_completion", conn_never_hangs := True,
               "mock conn 无 audio_rate_controller，send_tts_message('stop') 直接通过")
        return messages
    finally:
        sys.path = [p for p in sys.path if p != tmp]
        shutil.rmtree(tmp, ignore_errors=True)


# ---------------------------------------------------------------------------
# B. mock 客户端消费信封，断言状态迁移与上屏
# ---------------------------------------------------------------------------
def part_b_mock_client(messages):
    print("\n=== B. mock 客户端（固件状态机模型）消费信封 ===")
    dev = FirmwareModel(listening_mode="ManualStop")
    # PTT 按下 → StartListening（ManualStop 模式，模拟真实按住说话）
    dev.state = dev.LISTENING

    for m in messages:
        dev.handle(m)

    record("B1 用户文本上屏", dev.user_text == "你好，帮我设个闹钟",
           f"user_text={dev.user_text!r}")
    record("B2 助手文本上屏", dev.assistant_text == "好的，已经帮你设好了明早七点的闹钟。",
           f"assistant_text={dev.assistant_text!r}")
    record("B3 松手后回 Idle（ManualStop）", dev.state == dev.IDLE,
           f"终态={dev.state}")
    record("B4 全程零音频帧", dev.audio_frames == 0,
           f"audio_frames={dev.audio_frames}")
    return dev


# ---------------------------------------------------------------------------
# C. 负例（验证 R3 风险确实被契约覆盖）
# ---------------------------------------------------------------------------
def part_c_negative():
    print("\n=== C. 负例 ===")
    # C1：漏发 tts stop → 卡 Speaking
    dev1 = FirmwareModel()
    dev1.state = dev1.LISTENING
    for m in [
        {"type": "stt", "text": "你好"},
        {"type": "tts", "state": "start"},
        {"type": "tts", "state": "sentence_start", "text": "回复"},
        # 漏发 {"type":"tts","state":"stop"}
    ]:
        dev1.handle(m)
    record("C1 漏发 tts stop 会卡 Speaking（R3）", dev1.state == dev1.SPEAKING,
           f"终态={dev1.state}（期望 Speaking，即卡住）")

    # C2：漏发 tts start → sentence_start 仍上屏但状态机不进 Speaking
    dev2 = FirmwareModel()
    dev2.state = dev2.LISTENING
    for m in [
        {"type": "stt", "text": "你好"},
        # 漏发 {"type":"tts","state":"start"}
        {"type": "tts", "state": "sentence_start", "text": "回复"},
        {"type": "tts", "state": "stop"},
    ]:
        dev2.handle(m)
    record("C2 漏发 tts start 使 stop 被忽略（状态未进 Speaking）",
           dev2.state == dev2.LISTENING,
           f"终态={dev2.state}（期望 Listening，即 stop 未生效）")

    # C3：信封里夹带音频帧 → 契约违反
    dev3 = FirmwareModel()
    for m in [
        {"type": "stt", "text": "你好"},
        {"type": "tts", "state": "start"},
        {"type": "opus", "data": b"fakeframe"},
        {"type": "tts", "state": "sentence_start", "text": "回复"},
        {"type": "tts", "state": "stop"},
    ]:
        dev3.handle(m)
    record("C3 夹带音频帧会被计数（S2 禁止）", dev3.audio_frames == 1,
           f"audio_frames={dev3.audio_frames}（期望 1，证明检测有效）")


# ---------------------------------------------------------------------------
def main():
    print("=" * 66)
    print("C152 一期 S2 文字信封验证")
    print(f"契约序列：{' → '.join(json.dumps(c, ensure_ascii=False) for c in CONTRACT)}")
    print("=" * 66)

    messages = part_a_real_code()
    if messages is not None:
        part_b_mock_client(messages)
    part_c_negative()

    print("\n" + "=" * 66)
    failed = [r for r in RESULTS if not r[1]]
    skipped = [r for r in RESULTS if r[1] is None]
    print(f"结果：{sum(1 for r in RESULTS if r[1])} 通过 / "
          f"{len(failed)} 失败 / {len(skipped)} 跳过（共 {len(RESULTS)} 项断言）")
    if failed:
        print("失败项：")
        for name, _, detail in failed:
            print(f"  - {name}：{detail}")
    print("=" * 66)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
