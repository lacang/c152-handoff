"""No-cost Bridge protocol test using fake speech and chat providers."""

from __future__ import annotations

import asyncio
import base64
import io
import json
import os
import stat
import subprocess
import struct
import tempfile
import unittest
import uuid
from unittest import mock
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from c152_bridge import app  # noqa: E402
from c152_bridge.doubao_voice import DoubaoDuplex, DoubaoRealtimeError  # noqa: E402
from c152_bridge import providers  # noqa: E402
from c152_bridge.providers import (  # noqa: E402
    DSHHeadlessChat,
    OpenAIChat,
    ProviderRequestError,
    _feiyu_failure_code,
)
import feiyu_gateway  # noqa: E402


class FakeWebSocket:
    def __init__(self) -> None:
        self.sent: list[str | bytes] = []

    async def send(self, value: str | bytes) -> None:
        self.sent.append(value)


class FakeChatHttpResponse:
    def __init__(self, status: int, content_type: str = "application/json") -> None:
        self.status = status
        self.content_type = content_type
        self.content = self

    async def __aenter__(self):
        return self

    async def __aexit__(self, *_args) -> None:
        return None

    async def json(self, **_kwargs):
        return {"choices": [{"message": {"content": "收到"}}]}

    async def readline(self):
        return b"data: [DONE]\n"


class FakeChatHttpSession:
    def __init__(self, response) -> None:
        self.response = response

    async def __aenter__(self):
        return self

    async def __aexit__(self, *_args) -> None:
        return None

    def post(self, *_args, **_kwargs):
        if isinstance(self.response, BaseException):
            raise self.response
        return self.response


class FakeAsyncStdin:
    def write(self, _value: bytes) -> None:
        pass

    async def drain(self) -> None:
        pass

    def close(self) -> None:
        pass


class FakeAsyncStdout:
    def __aiter__(self):
        return self

    async def __anext__(self):
        raise StopAsyncIteration


class FakeTimeoutContext:
    async def __aenter__(self):
        return None

    async def __aexit__(self, *_args) -> None:
        return None


class FakeHeadlessProcess:
    def __init__(self, return_code: int) -> None:
        self.stdin = FakeAsyncStdin()
        self.stdout = FakeAsyncStdout()
        self.returncode = None
        self.final_return_code = return_code

    async def wait(self) -> int:
        self.returncode = self.final_return_code
        return self.final_return_code

    def terminate(self) -> None:
        self.returncode = -15


class FakeChat:
    async def stream(self, history, mode: str, input_mode: str):
        assert history[-1] == {"role": "user", "content": "你好"}
        assert mode == "companion"
        assert input_mode == "ptt"
        yield "我在听。"


class FailingChat:
    async def stream(self, history, mode: str, input_mode: str):
        raise ProviderRequestError("feiyu_quota")
        yield ""


class UnexpectedFailingChat:
    async def stream(self, history, mode: str, input_mode: str):
        raise RuntimeError("private upstream diagnostic")
        yield ""


class CapturingChat:
    def __init__(self, answer: str) -> None:
        self.answer = answer
        self.histories: list[list[dict[str, str]]] = []

    async def stream(self, history, mode: str, input_mode: str):
        self.histories.append(list(history))
        yield self.answer


class FakeDoubao:
    def __init__(self) -> None:
        pcm_24k = struct.pack("<h", 1000) * 1920
        self.events = [
            {
                "type": "conversation.item.input_audio_transcription.completed",
                "transcript": "你好",
            },
            {
                "type": "response.output_audio.delta",
                "delta": base64.b64encode(pcm_24k).decode("ascii"),
            },
            {"type": "response.done"},
        ]
        self.tool_results: list[tuple[str, str]] = []
        self.spoken_text: list[str] = []
        self.audio_frames: list[bytes] = []
        self.audio_commits = 0
        self.audio_mute_commits = 0
        self.control_events: list[str] = []

    async def connect(self) -> None:
        pass

    async def start(self, mode: str) -> None:
        assert mode == "companion"

    async def receive(self) -> dict:
        return self.events.pop(0)

    async def send(self, kind: str, **fields) -> None:
        self.control_events.append(kind)
        if kind == "input_audio_buffer.commit":
            self.audio_commits += 1
        elif kind == "input_audio_mute.commit":
            self.audio_mute_commits += 1

    async def send_audio(self, frame: bytes) -> None:
        assert len(frame) == 640  # Seeduplex input: 20 ms of 16 kHz PCM16.
        self.audio_frames.append(frame)

    async def send_tool_result(self, call_id: str, text: str) -> None:
        self.tool_results.append((call_id, text))

    async def send_tool_results(self, call_ids: list[str], text: str) -> None:
        self.tool_results.extend((call_id, text) for call_id in call_ids)

    async def speak_text(self, text: str) -> None:
        self.spoken_text.append(text)
        pcm_24k = struct.pack("<h", 1000) * 1920
        self.events = [
            {
                "type": "response.output_audio.delta",
                "delta": base64.b64encode(pcm_24k).decode("ascii"),
            },
            {"type": "response.done"},
        ]

    async def wait_for_response_cancelled(self, timeout: float = 3.0) -> str:
        return "response.canceled"

    async def interrupt(self) -> None:
        self.control_events.append("response.cancel")

    async def close(self) -> None:
        pass


class ContinuousFakeDoubao:
    """Scripted persistent provider session for no-network continuous tests."""

    instances: list["ContinuousFakeDoubao"] = []

    def __init__(self) -> None:
        self.events: asyncio.Queue[dict] = asyncio.Queue()
        self.events.put_nowait({"type": "input_audio_buffer.speech_started"})
        self.events.put_nowait({
            "type": "conversation.item.input_audio_transcription.completed",
            "transcript": "你好",
        })
        self.sent_audio: list[bytes] = []
        self.sent_events: list[str] = []
        self.spoken: list[str] = []
        self.connect_count = self.start_count = self.close_count = 0
        self.phase = "connect"
        self.log_id = "mock-continuous"
        self.instances.append(self)

    async def connect(self) -> None:
        self.connect_count += 1

    async def start(self, _mode: str) -> None:
        self.start_count += 1

    async def receive(self, *, continuous: bool = False) -> dict:
        return await self.events.get()

    async def send(self, kind: str, **_fields) -> None:
        self.sent_events.append(kind)

    async def send_audio(self, frame: bytes) -> None:
        self.sent_audio.append(frame)

    async def speak_text(self, text: str) -> None:
        self.spoken.append(text)
        pcm = struct.pack("<h", 1000) * 1920
        await self.events.put({
            "type": "response.output_audio.delta",
            "delta": base64.b64encode(pcm).decode("ascii"),
        })
        await self.events.put({"type": "response.done"})

    async def interrupt(self) -> None:
        self.sent_events.append("response.cancel")
        await self.events.put({"type": "response.canceled"})

    async def close(self) -> None:
        self.close_count += 1


class MultiModeFakeDoubao(FakeDoubao):
    async def start(self, mode: str) -> None:
        self.started_mode = mode


class EarlyFinalDoubao(FakeDoubao):
    """Models server VAD finalizing before the device's turn.end is drained."""

    def __init__(self) -> None:
        super().__init__()
        self.events = [{
            "type": "conversation.item.input_audio_transcription.completed",
            "transcript": "你好",
        }]
        self.input_committed = False
        self.closed_before_upload_finished = False

    async def send(self, kind: str, **fields) -> None:
        await super().send(kind, **fields)
        if kind == "input_audio_mute.commit":
            self.input_committed = True

    async def close(self) -> None:
        if self.audio_frames and not self.input_committed:
            self.closed_before_upload_finished = True


class FailingDoubao(FakeDoubao):
    async def receive(self) -> dict:
        raise DoubaoRealtimeError("mock_audio_rejected", "mock-log-123", "await_model")


class SilentNoticeDoubao(FakeDoubao):
    async def speak_text(self, text: str) -> None:
        self.spoken_text.append(text)
        self.events = [{"type": "response.done"}]


class UnexpectedFailureDoubao(FakeDoubao):
    def __init__(self) -> None:
        super().__init__()
        self.phase = "await_model"

    async def receive(self) -> dict:
        raise RuntimeError("private provider payload must not be logged")


class UploadFailureDoubao(FakeDoubao):
    async def receive(self) -> dict:
        await asyncio.Future()

    async def send_audio(self, frame: bytes) -> None:
        raise RuntimeError("private socket payload must not be logged")


class BypassingDoubao(FakeDoubao):
    def __init__(self) -> None:
        super().__init__()
        # Seeduplex may start its own answer before the final ASR event. The
        # Bridge must discard that audio, route the transcript to the selected
        # brain, then play only the replacement TTS for the brain's response.
        pcm_24k = struct.pack("<h", 1000) * 1920
        encoded = base64.b64encode(pcm_24k).decode("ascii")
        self.events = [
            {"type": "response.output_audio.delta", "delta": encoded},
            # A canceled native response may finish before the final ASR event.
            # That completion must not be mistaken for the later brain TTS.
            {"type": "response.done"},
            {
                "type": "conversation.item.input_audio_transcription.completed",
                "transcript": "你好",
            },
            {"type": "response.output_audio.delta", "delta": encoded},
            {"type": "response.done"},
        ]


class FakeProviderSocket:
    def __init__(self) -> None:
        self.sent: list[str] = []
        self.closed = False

    async def send(self, value: str) -> None:
        self.sent.append(value)

    async def recv(self) -> str:
        if self.sent and json.loads(self.sent[-1]).get("type") == "session.close":
            return '{"type":"session.closed"}'
        return '{"type":"session.created"}'

    async def close(self) -> None:
        self.closed = True


class FakeProviderSocketWithError(FakeProviderSocket):
    async def recv(self) -> str:
        return json.dumps({
            "type": "error",
            "event_id": "server-event-7",
            "error": {
                "type": "server_error",
                "code": "mock_audio_rejected",
                "param": "audio.input",
                "event_id": "client-event-5",
                "log_id": "mock-log-123",
            },
        })


class FakeProviderSocketWithSessionFailure(FakeProviderSocket):
    async def recv(self) -> str:
        return json.dumps({
            "type": "session.failed",
            "event_id": "server-event-8",
            "error": {"type": "server_error", "code": "session_failed"},
        })


class FakeProviderSocketWithCancelInterleaving(FakeProviderSocket):
    def __init__(self) -> None:
        super().__init__()
        self.incoming = [
            {"type": "conversation.item.input_audio_transcription.delta", "delta": "discarded-from-test"},
            {"type": "conversation.item.input_audio_transcription.completed", "transcript": "你好"},
            {"type": "response.output_audio.delta", "delta": "native-answer-must-be-discarded"},
            {"type": "response.canceled"},
        ]

    async def recv(self) -> str:
        if self.incoming:
            return json.dumps(self.incoming.pop(0), ensure_ascii=False)
        return '{"type":"session.closed"}'


class FakeHangingProviderSocket(FakeProviderSocket):
    async def recv(self) -> str:
        await asyncio.Future()
        return ""


class BridgeMockE2ETest(unittest.IsolatedAsyncioTestCase):
    async def test_remote_hardware_diagnostic_correlates_result_by_test_id(self) -> None:
        ws = FakeWebSocket()
        session = app.BridgeSession(ws, "device-test", {})
        pending = asyncio.create_task(session.run_hardware_diagnostics())
        await asyncio.sleep(0)
        request = json.loads(ws.sent[-1])
        self.assertEqual(request["type"], "diagnostics.run")
        self.assertEqual(request["profile"], "safe_hardware")
        result = {
            "type": "diagnostics.result",
            "session_id": session.session_id,
            "event_id": 0,
            "test_id": request["test_id"],
            "status": "ok",
            "face_ready": True,
            "audio_ready": True,
            "mic_enabled": False,
            "mic_probe_samples": 5120,
            "mic_probe_rms": 80,
            "mic_probe_peak": 300,
            "speaker_samples": 1920,
            "speaker_path": "i2s_write_only",
            "transcript": "must not be included",
        }
        await session.handle_text(json.dumps(result))
        received = await pending
        self.assertEqual(received["status"], "ok")
        self.assertEqual(received["mic_probe_samples"], 5120)
        self.assertNotIn("transcript", received)

    async def test_remote_hardware_diagnostic_refuses_busy_session(self) -> None:
        session = app.BridgeSession(FakeWebSocket(), "device-test", {})
        session.turn = object()
        self.assertEqual(await session.run_hardware_diagnostics(), {
            "status": "busy", "reason": "bridge_session_busy",
        })

    async def test_continuous_listen_protocol_accepts_stream_audio_and_stop(self) -> None:
        ws = FakeWebSocket()
        session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
        stream_id = str(uuid.uuid4())
        release = asyncio.Event()

        async def hold_stream(_stream) -> None:
            await release.wait()

        with mock.patch.object(session, "run_continuous", hold_stream):
            await session.handle_text(json.dumps({
                "type": "listen.mode.set", "mode": "continuous",
                "stream_id": stream_id, "session_id": session.session_id, "event_id": 1,
            }))
            stream = session.listen_stream
            self.assertIsNotNone(stream)
            payload = struct.pack("<h", 12) * app.SAMPLES
            await session.handle_binary(app._audio_header(1, stream_id, 0) + payload)
            self.assertEqual(stream.sequence, 1)
            self.assertEqual(stream.audio.get_nowait(), payload)
            await session.handle_text(json.dumps({
                "type": "listen.stop", "stream_id": stream_id,
                "session_id": session.session_id, "event_id": 2,
            }))
            self.assertTrue(stream.ended)
            self.assertIsNone(stream.audio.get_nowait())
            events = [json.loads(item)["type"] for item in ws.sent if isinstance(item, str)]
            self.assertIn("listen.accepted", events)
            release.set()
            await asyncio.gather(stream.task, return_exceptions=True)

    async def test_continuous_listen_duplicate_is_idempotent_and_new_id_reaps_old(self) -> None:
        ws = FakeWebSocket()
        session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
        first_id, second_id = str(uuid.uuid4()), str(uuid.uuid4())
        started, cancelled = asyncio.Event(), asyncio.Event()

        async def hold_stream(_stream) -> None:
            started.set()
            try:
                await asyncio.Future()
            finally:
                cancelled.set()

        def request(stream_id: str, event_id: int) -> str:
            return json.dumps({
                "type": "listen.mode.set", "mode": "continuous",
                "stream_id": stream_id, "session_id": session.session_id,
                "event_id": event_id,
            })

        with mock.patch.object(session, "run_continuous", hold_stream):
            await session.handle_text(request(first_id, 1))
            first_stream = session.listen_stream
            await started.wait()
            await session.handle_text(request(first_id, 2))
            self.assertIs(session.listen_stream, first_stream)
            self.assertFalse(first_stream.task.done())

            await session.handle_text(request(second_id, 3))
            self.assertTrue(cancelled.is_set())
            self.assertIsNot(session.listen_stream, first_stream)
            self.assertEqual(session.listen_stream.stream_id, second_id)
            events = [json.loads(item) for item in ws.sent if isinstance(item, str)]
            self.assertTrue(any(e.get("duplicate") for e in events if e["type"] == "listen.accepted"))
            session.listen_stream.task.cancel()
            await asyncio.gather(session.listen_stream.task, return_exceptions=True)

    async def test_openai_chat_http_failure_is_safe_and_speaks_fallback(self) -> None:
        response = FakeChatHttpResponse(502)
        original_session = providers.aiohttp.ClientSession
        providers.aiohttp.ClientSession = lambda **_kwargs: FakeChatHttpSession(response)
        try:
            with mock.patch.dict(os.environ, {
                "HERMES_BASE_URL": "https://example.invalid/v1",
                "HERMES_API_KEY": "test-secret",
                "HERMES_MODEL": "test-model",
            }):
                chat = OpenAIChat("HERMES")
                with self.assertRaises(ProviderRequestError) as raised:
                    async for _ in chat.stream(
                        [{"role": "user", "content": "你好"}], "hermes", "ptt"
                    ):
                        pass
            self.assertEqual(raised.exception.code, "chat_http_502")
            self.assertNotIn("test-secret", str(raised.exception))

            original_voice = app.DoubaoDuplex
            app.DoubaoDuplex = MultiModeFakeDoubao
            try:
                ws = FakeWebSocket()
                session = app.BridgeSession(ws, "mock-device", {"hermes": chat})
                turn = app.Turn(str(uuid.uuid4()), "ptt", "hermes")
                turn.audio.put_nowait(None)
                session.turn = turn
                await session.run_turn(turn)
                events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
                self.assertIn("tts.start", [event["type"] for event in events])
                error = next(event for event in events if event["type"] == "turn.error")
                self.assertEqual(error["code"], "brain_unavailable")
                self.assertEqual(error["provider_code"], "chat_http_502")
            finally:
                app.DoubaoDuplex = original_voice
        finally:
            providers.aiohttp.ClientSession = original_session

    async def test_openai_chat_transport_and_empty_stream_have_safe_codes(self) -> None:
        original_session = providers.aiohttp.ClientSession
        for response, expected in (
            (asyncio.TimeoutError(), "chat_timeout"),
            (FakeChatHttpResponse(200, "text/event-stream"), "chat_empty_response"),
        ):
            with self.subTest(expected=expected):
                providers.aiohttp.ClientSession = lambda **_kwargs: FakeChatHttpSession(response)
                with mock.patch.dict(os.environ, {
                    "HERMES_BASE_URL": "https://example.invalid/v1",
                    "HERMES_API_KEY": "test-secret",
                }):
                    chat = OpenAIChat("HERMES")
                    with self.assertRaises(ProviderRequestError) as raised:
                        async for _ in chat.stream(
                            [{"role": "user", "content": "你好"}], "hermes", "ptt"
                        ):
                            pass
                    self.assertEqual(raised.exception.code, expected)
        providers.aiohttp.ClientSession = original_session

    async def test_feiyu_headless_runtime_failure_is_normalized(self) -> None:
        chat = object.__new__(DSHHeadlessChat)
        chat.command = "/fake/dsh"
        chat.script_mode = False
        chat.timeout = 1
        process = FakeHeadlessProcess(return_code=7)
        with mock.patch.object(providers.asyncio, "create_subprocess_exec", return_value=process):
            with mock.patch.object(
                providers.asyncio, "timeout", return_value=FakeTimeoutContext(), create=True
            ):
                with self.assertRaises(ProviderRequestError) as raised:
                    async for _ in chat.stream([{"role": "user", "content": "你好"}], "feiyu"):
                        pass
        self.assertEqual(raised.exception.code, "feiyu_headless_exit")
        self.assertNotIn("private", str(raised.exception))

    async def test_each_workbench_receives_only_its_own_routed_voice_turn(self) -> None:
        chats = {
            "companion": CapturingChat("陪伴模式答复"),
            "feiyu": CapturingChat("大肥鱼答复"),
            "hermes": CapturingChat("Hermes 答复"),
        }
        voices: list[MultiModeFakeDoubao] = []

        def fake_voice_factory() -> MultiModeFakeDoubao:
            voice = MultiModeFakeDoubao()
            voices.append(voice)
            return voice

        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = fake_voice_factory
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", chats)
            for mode, chat in chats.items():
                calls_before = {name: len(item.histories) for name, item in chats.items()}
                turn = app.Turn(
                    str(uuid.uuid4()), "ptt", mode,
                    conversation_id=session.conversation_id_for(mode),
                )
                turn.audio.put_nowait(None)
                session.turn = turn
                await session.run_turn(turn)
                self.assertEqual(voices[-1].started_mode, mode)
                self.assertEqual(chat.histories[-1][-1], {"role": "user", "content": "你好"})
                event = next(
                    json.loads(raw) for raw in reversed(ws.sent)
                    if isinstance(raw, str) and json.loads(raw).get("type") == "turn.completed"
                )
                self.assertEqual(event["agent_id"], mode)
                self.assertEqual(event["conversation_id"], session.conversation_id_for(mode))
                for other_mode, other_chat in chats.items():
                    expected_calls = calls_before[other_mode] + (other_mode == mode)
                    self.assertEqual(len(other_chat.histories), expected_calls)
        finally:
            app.DoubaoDuplex = original_voice

    async def test_persistent_histories_survive_reload_and_remain_device_scoped(self) -> None:
        previous_db = app.MEMORY_DB
        try:
            with tempfile.TemporaryDirectory() as directory:
                app.MEMORY_DB = os.path.join(directory, "private", "memory.sqlite3")
                device_a = {
                    ("companion", "companion"): [
                        {"role": "user", "content": "记住我的咖啡偏好"},
                        {"role": "assistant", "content": "已记住"},
                    ],
                    ("hermes", "hermes"): [
                        {"role": "user", "content": "检查服务器状态"},
                    ],
                }
                device_b = {
                    ("companion", "companion"): [
                        {"role": "user", "content": "另一台设备的独立上下文"},
                    ],
                }
                app._save_persistent_history("device-a", device_a)
                app._save_persistent_history("device-b", device_b)
                reloaded_a = app._load_persistent_history("device-a")
                reloaded_b = app._load_persistent_history("device-b")
                self.assertEqual(reloaded_a, device_a)
                self.assertEqual(reloaded_b, device_b)
                self.assertNotEqual(
                    reloaded_a[("companion", "companion")],
                    reloaded_b[("companion", "companion")],
                )
                self.assertEqual(
                    stat.S_IMODE(os.stat(app.MEMORY_DB).st_mode), 0o600
                )
                self.assertEqual(
                    stat.S_IMODE(os.stat(os.path.dirname(app.MEMORY_DB)).st_mode), 0o700
                )
                app._delete_persistent_history("device-a")
                self.assertEqual(app._load_persistent_history("device-a"), {})
                self.assertEqual(app._load_persistent_history("device-b"), device_b)
        finally:
            app.MEMORY_DB = previous_db

    async def test_workbench_histories_remain_independent(self) -> None:
        chats = {
            "companion": CapturingChat("陪伴回复"),
            "feiyu": CapturingChat("大肥鱼回复"),
            "hermes": CapturingChat("Hermes 回复"),
        }
        session = app.BridgeSession(FakeWebSocket(), "mock-device", chats)
        for mode in chats:
            session.record_exchange(mode, f"{mode} 的旧问题", f"{mode} 的旧回答")
        for mode, chat in chats.items():
            turn = app.Turn(str(uuid.uuid4()), "ptt", mode, conversation_id=session.conversation_id_for(mode))
            turn.final_text = f"{mode} 的新问题"
            self.assertEqual(await session.brain_answer(turn, mode), chat.answer)
            sent_history = chat.histories[-1]
            self.assertEqual(sent_history[-3:], [
                {"role": "user", "content": f"{mode} 的旧问题"},
                {"role": "assistant", "content": f"{mode} 的旧回答"},
                {"role": "user", "content": f"{mode} 的新问题"},
            ])
            for other_mode in chats.keys() - {mode}:
                self.assertFalse(any(other_mode in item["content"] for item in sent_history))

    async def test_conversation_ids_are_stable_and_isolated_by_workbench(self) -> None:
        ws = FakeWebSocket()
        chats = {"companion": FakeChat(), "feiyu": FakeChat(), "hermes": FakeChat()}
        first = app.BridgeSession(ws, "mock-device", chats)
        second = app.BridgeSession(FakeWebSocket(), "mock-device", chats)
        other_device = app.BridgeSession(FakeWebSocket(), "other-device", chats)

        companion = first.conversation_id_for("companion")
        self.assertEqual(companion, second.conversation_id_for("companion"))
        self.assertNotEqual(companion, first.conversation_id_for("feiyu"))
        self.assertNotEqual(companion, first.conversation_id_for("hermes"))
        self.assertNotEqual(companion, other_device.conversation_id_for("companion"))
        for conversation_id in (
            companion,
            first.conversation_id_for("feiyu"),
            first.conversation_id_for("hermes"),
        ):
            uuid.UUID(conversation_id)

        await first.handle_text(json.dumps({
            "type": "session.start",
            "protocol": 1,
            "audio": {
                "codec": "pcm_s16le", "sample_rate": 16000,
                "channels": 1, "frame_ms": 40,
            },
        }))
        ready = json.loads(ws.sent[-1])
        self.assertGreater(ready["timestamp_unix_ms"], 0)
        self.assertEqual(ready["conversation_ids"]["companion"], companion)
        self.assertNotEqual(
            ready["conversation_ids"]["companion"],
            ready["conversation_ids"]["feiyu"],
        )
        await first.handle_text(json.dumps({
            "type": "mode.set", "session_id": first.session_id, "event_id": 1,
            "mode": "hermes",
        }))
        updated = json.loads(ws.sent[-1])
        self.assertEqual(updated["type"], "mode.updated")
        self.assertEqual(updated["conversation_id"], first.conversation_id_for("hermes"))

    async def test_mode_switch_ack_is_correlated_and_does_not_reroute_active_turn(self) -> None:
        ws = FakeWebSocket()
        chats = {
            "companion": CapturingChat("陪伴回复"),
            "hermes": CapturingChat("Hermes 回复"),
        }
        session = app.BridgeSession(ws, "mock-device", chats)
        active_turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
        session.turn = active_turn

        await session.handle_text(json.dumps({
            "type": "mode.set", "session_id": session.session_id,
            "event_id": 47, "mode": "hermes",
        }))

        ack = json.loads(ws.sent[-1])
        self.assertEqual(ack["type"], "mode.updated")
        self.assertEqual(ack["mode"], "hermes")
        self.assertEqual(ack["request_event_id"], 47)
        self.assertEqual(session.mode, "hermes")
        self.assertEqual(active_turn.mode, "companion")

    def test_feiyu_failures_are_safely_classified(self) -> None:
        cases = {
            "request timed out: private detail": "feiyu_timeout",
            "HTTP 401 invalid API key private-secret-fragment": "feiyu_auth",
            "429 quota exceeded user transcript": "feiyu_quota",
            "headless exited with exit code 1": "feiyu_headless_exit",
            "大肥鱼无回复": "feiyu_empty_answer",
            "session context expired": "feiyu_session_error",
            "internal exception with private detail": "feiyu_task_error",
        }
        for detail, expected in cases.items():
            with self.subTest(expected=expected):
                code = _feiyu_failure_code(detail)
                self.assertEqual(code, expected)
                self.assertNotIn("private", code)
                self.assertNotIn("transcript", code)

    async def test_brain_failure_speaks_status_and_returns_safe_code(self) -> None:
        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = FakeDoubao
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FailingChat()})
            turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
            turn.audio.put_nowait(None)
            session.turn = turn
            await session.run_turn(turn)

            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            kinds = [event["type"] for event in events]
            self.assertIn("assistant.text.delta", kinds)
            self.assertIn("tts.start", kinds)
            self.assertIn("tts.end", kinds)
            error = next(event for event in events if event["type"] == "turn.error")
            self.assertEqual(error["code"], "brain_unavailable")
            self.assertEqual(error["provider_code"], "feiyu_quota")
            self.assertEqual(len([value for value in ws.sent if isinstance(value, bytes)]), 2)
            self.assertEqual(session.histories, {})
        finally:
            app.DoubaoDuplex = original_voice

    async def test_brain_failure_without_notice_audio_is_logged_and_marked(self) -> None:
        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = SilentNoticeDoubao
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FailingChat()})
            turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
            turn.audio.put_nowait(None)
            session.turn = turn
            with self.assertLogs("c152_bridge", level="WARNING") as captured:
                await session.run_turn(turn)
            self.assertTrue(any("failure_notice_silent" in line for line in captured.output))
            self.assertTrue(all("private provider payload" not in line for line in captured.output))
            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            error = next(event for event in events if event["type"] == "turn.error")
            self.assertEqual(error["code"], "brain_unavailable")
            self.assertFalse(error["notice_audio"])
            self.assertNotIn("tts.start", [event["type"] for event in events])
        finally:
            app.DoubaoDuplex = original_voice

    async def test_unexpected_provider_failure_includes_only_safe_phase(self) -> None:
        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = UnexpectedFailureDoubao
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
            turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
            turn.audio.put_nowait(None)
            session.turn = turn
            with self.assertLogs("c152_bridge", level="WARNING") as captured:
                await session.run_turn(turn)
            self.assertIn("phase=await_model", captured.output[0])
            self.assertNotIn("private provider payload", captured.output[0])
            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            error = next(event for event in events if event["type"] == "turn.error")
            self.assertEqual(error["code"], "turn_failed")
            self.assertEqual(error["failure_phase"], "await_model")
        finally:
            app.DoubaoDuplex = original_voice

    async def test_audio_upload_failure_is_propagated_without_provider_timeout(self) -> None:
        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = UploadFailureDoubao
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
            turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
            turn.audio.put_nowait(bytes(app.PCM_BYTES))
            turn.audio.put_nowait(None)

            await asyncio.wait_for(session.run_turn(turn), timeout=0.5)

            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            error = next(event for event in events if event["type"] == "turn.error")
            self.assertEqual(error["code"], "turn_failed")
            self.assertEqual(error["failure_phase"], "audio_upload")
            self.assertNotIn("private", json.dumps(events))
        finally:
            app.DoubaoDuplex = original_voice

    async def test_audio_queue_accepts_three_full_device_batches_without_dropping_turn(self) -> None:
        ws = FakeWebSocket()
        session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
        turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
        session.turn = turn
        batch = bytes(app.PCM_BYTES * app.MAX_INPUT_BATCH_FRAMES)

        for sequence in (0, app.MAX_INPUT_BATCH_FRAMES, 2 * app.MAX_INPUT_BATCH_FRAMES):
            await session.handle_binary(app._audio_header(1, turn.turn_id, sequence) + batch)

        self.assertEqual(turn.audio.qsize(), 3 * app.MAX_INPUT_BATCH_FRAMES)
        self.assertFalse(turn.cancelled.is_set())
        self.assertEqual(turn.audio_frame_count, 3 * app.MAX_INPUT_BATCH_FRAMES)
        events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
        self.assertNotIn("audio_backpressure", [event.get("code") for event in events])

    async def test_early_server_vad_final_waits_for_pcm_uploader_before_closing_socket(self) -> None:
        voices: list[EarlyFinalDoubao] = []

        def voice_factory():
            voice = EarlyFinalDoubao()
            voices.append(voice)
            return voice

        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = voice_factory
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
            turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
            turn.audio.put_nowait(bytes(app.PCM_BYTES))
            turn.audio.put_nowait(None)
            session.turn = turn

            await asyncio.wait_for(session.run_turn(turn), timeout=1.0)

            self.assertGreaterEqual(len(voices), 2)
            self.assertEqual(len(voices[0].audio_frames), 2)
            self.assertTrue(voices[0].input_committed)
            self.assertFalse(voices[0].closed_before_upload_finished)
            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            kinds = [event["type"] for event in events]
            self.assertIn("tts.start", kinds)
            self.assertIn("turn.completed", kinds)
            self.assertNotIn("turn.error", kinds)
        finally:
            app.DoubaoDuplex = original_voice

    async def test_final_asr_without_turn_end_is_bounded_and_flushes_existing_pcm(self) -> None:
        voices: list[EarlyFinalDoubao] = []

        def voice_factory():
            voice = EarlyFinalDoubao()
            voices.append(voice)
            return voice

        original_voice = app.DoubaoDuplex
        original_timeout = app.UPLOAD_DRAIN_TIMEOUT_SECONDS
        app.DoubaoDuplex = voice_factory
        # One 80 ms source frame is paced as four 20 ms provider packets; the
        # timeout must allow that queued PCM to drain after the missing end marker.
        app.UPLOAD_DRAIN_TIMEOUT_SECONDS = 0.1
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
            turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
            turn.audio.put_nowait(bytes(app.PCM_BYTES))
            session.turn = turn

            with self.assertLogs("c152_bridge", level="WARNING") as captured:
                await asyncio.wait_for(session.run_turn(turn), timeout=1.0)

            self.assertTrue(turn.audio_ended)
            self.assertGreaterEqual(len(voices), 2)
            self.assertEqual(len(voices[0].audio_frames), 2)
            self.assertTrue(voices[0].input_committed)
            self.assertFalse(voices[0].closed_before_upload_finished)
            self.assertTrue(any("device_end_missing" in line for line in captured.output))
            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            self.assertIn("turn.completed", [event["type"] for event in events])
        finally:
            app.DoubaoDuplex = original_voice
            app.UPLOAD_DRAIN_TIMEOUT_SECONDS = original_timeout

    async def test_cancel_ack_wait_preserves_interleaved_asr_events(self) -> None:
        provider = DoubaoDuplex()
        provider.ws = FakeProviderSocketWithCancelInterleaving()

        self.assertEqual(await provider.wait_for_response_cancelled(), "response.canceled")
        delta = await provider.receive()
        final = await provider.receive()
        self.assertEqual(delta["type"], "conversation.item.input_audio_transcription.delta")
        self.assertEqual(final["type"], "conversation.item.input_audio_transcription.completed")
        self.assertEqual(final["transcript"], "你好")

    async def test_native_reply_is_discarded_and_selected_brain_reply_is_spoken(self) -> None:
        voices: list[BypassingDoubao] = []

        def fake_voice_factory() -> BypassingDoubao:
            voice = BypassingDoubao()
            voices.append(voice)
            return voice

        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = fake_voice_factory
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
            turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
            turn.audio.put_nowait(None)
            session.turn = turn
            await session.run_turn(turn)
            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            self.assertEqual(events[-1]["type"], "turn.completed")
            self.assertEqual(events[-1]["text"], "我在听。")
            self.assertEqual(voices[0].spoken_text, [])
            self.assertEqual(voices[1].spoken_text, ["我在听。"])
            self.assertEqual(len([value for value in ws.sent if isinstance(value, bytes)]), 2)
        finally:
            app.DoubaoDuplex = original_voice

    async def test_empty_ptt_turn_fails_fast_without_committing_provider_audio(self) -> None:
        voices: list[FakeDoubao] = []

        def fake_voice_factory() -> FakeDoubao:
            voice = FakeDoubao()
            voices.append(voice)
            return voice

        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = fake_voice_factory
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
            turn_id = str(uuid.uuid4())
            await session.handle_text(json.dumps({
                "type": "turn.start", "session_id": session.session_id,
                "turn_id": turn_id, "event_id": 1,
                "mode": "companion", "input_mode": "ptt",
            }))
            active_turn = session.turn
            self.assertIsNotNone(active_turn)
            with self.assertLogs("c152_bridge", level="INFO") as captured:
                await session.handle_text(json.dumps({
                    "type": "turn.end", "session_id": session.session_id,
                    "turn_id": turn_id, "event_id": 2,
                    "capture_hold_ms": 2_400,
                    "mic_record_requests": 25,
                    "mic_callback_blocks": 23,
                    "mic_captured_samples": 36_800,
                    "mic_callback_span_ms": 2_200,
                    "tx_send_calls": 7,
                    "tx_send_total_ms": 420,
                    "tx_send_max_ms": 180,
                    "tx_queue_high_water": 12,
                    "tx_overflow_events": 0,
                }))
            if active_turn and active_turn.task:
                try:
                    await active_turn.task
                except asyncio.CancelledError:
                    pass
            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            self.assertEqual([event["type"] for event in events], ["turn.accepted", "turn.error"])
            self.assertEqual(events[-1]["code"], "audio_empty")
            self.assertTrue(any(
                "device_capture" in line
                and "samples=36800" in line
                and "tx_total_ms=420" in line
                and "tx_queue_high_water=12" in line
                for line in captured.output
            ))
            self.assertIsNone(session.turn)
            self.assertTrue(all(voice.audio_commits == 0 for voice in voices))
        finally:
            app.DoubaoDuplex = original_voice

    async def test_provider_error_is_returned_as_safe_diagnostic_code(self) -> None:
        provider = DoubaoDuplex()
        provider.ws = FakeProviderSocketWithError()
        with self.assertRaises(DoubaoRealtimeError) as raised:
            await provider.receive()
        self.assertEqual(raised.exception.code, "mock_audio_rejected")
        self.assertEqual(raised.exception.log_id, "mock-log-123")
        self.assertEqual(raised.exception.phase, "connect")
        self.assertEqual(raised.exception.error_type, "server_error")
        self.assertEqual(raised.exception.param, "audio.input")
        self.assertEqual(raised.exception.event_id, "client-event-5")

        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = FailingDoubao
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
            turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
            turn.audio_first_received_at = 1.0
            turn.audio_last_received_at = 1.04
            turn.provider_audio_first_sent_at = 2.0
            turn.provider_audio_last_sent_at = 2.02
            turn.provider_audio_chunk_count = 2
            turn.provider_commit_at = 2.03
            session.turn = turn
            with self.assertLogs("c152_bridge", level="WARNING") as captured:
                await session.run_turn(turn)
            self.assertIn("device_uplink_ms=40", captured.output[0])
            self.assertIn("provider_audio_chunks=2", captured.output[0])
            self.assertIn("provider_audio_ms=20", captured.output[0])
            self.assertRegex(captured.output[0], r"provider_commit_wait_ms=\d+")
            events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            self.assertEqual(events[-1]["type"], "turn.error")
            self.assertEqual(events[-1]["code"], "voice_provider_error")
            self.assertEqual(events[-1]["provider_code"], "mock_audio_rejected")
            self.assertEqual(events[-1]["provider_phase"], "await_model")
            self.assertEqual(events[-1]["provider_logid"], "mock-log-123")
        finally:
            app.DoubaoDuplex = original_voice

    async def test_session_failed_is_reported_and_close_waits_for_ack(self) -> None:
        provider = DoubaoDuplex()
        failed_socket = FakeProviderSocketWithSessionFailure()
        provider.ws = failed_socket
        with self.assertRaises(DoubaoRealtimeError) as raised:
            await provider.receive()
        self.assertEqual(raised.exception.code, "session_failed")
        self.assertEqual(raised.exception.error_type, "server_error")

        close_socket = FakeProviderSocket()
        provider.ws = close_socket
        await provider.close()
        self.assertEqual(json.loads(close_socket.sent[-1])["type"], "session.close")
        self.assertTrue(close_socket.closed)
        self.assertIsNone(provider.ws)

    async def test_silent_provider_times_out_with_safe_phase(self) -> None:
        provider = DoubaoDuplex()
        provider.ws = FakeHangingProviderSocket()
        provider.timeout = 0.001
        provider.phase = "await_model"
        with self.assertRaises(DoubaoRealtimeError) as raised:
            await provider.receive()
        self.assertEqual(raised.exception.code, "receive_timeout")
        self.assertEqual(raised.exception.phase, "await_model")

    async def test_continuous_provider_receive_allows_idle_session(self) -> None:
        provider = DoubaoDuplex()
        provider.ws = FakeHangingProviderSocket()
        provider.timeout = 0.001
        provider.phase = "audio_upload"
        with self.assertRaises(asyncio.TimeoutError):
            # Continuous idle sessions intentionally disable the provider's
            # inactivity timeout; the caller still cancels on device/session state.
            await asyncio.wait_for(provider.receive(continuous=True), timeout=0.01)

    async def test_interrupted_turn_audio_cannot_enter_next_turn(self) -> None:
        ws = FakeWebSocket()
        session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
        old_turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
        session.turn = old_turn
        await session.handle_text(json.dumps({
            "type": "turn.interrupt",
            "session_id": session.session_id,
            "event_id": 1,
            "turn_id": old_turn.turn_id,
        }))
        self.assertTrue(old_turn.cancelled.is_set())
        self.assertIsNone(session.turn)

        new_turn = app.Turn(str(uuid.uuid4()), "ptt", "companion")
        session.turn = new_turn
        stale_pcm = b"\x01\x00" * (app.PCM_BYTES // 2)
        fresh_pcm = b"\x02\x00" * (app.PCM_BYTES // 2)
        await session.handle_binary(app._audio_header(1, old_turn.turn_id, 0) + stale_pcm)
        self.assertIs(session.turn, new_turn)
        self.assertEqual(new_turn.audio_sequence, 0)
        self.assertTrue(new_turn.audio.empty())

        await session.handle_binary(app._audio_header(1, new_turn.turn_id, 0) + fresh_pcm)
        self.assertEqual(new_turn.audio_sequence, 1)
        self.assertEqual(new_turn.audio.get_nowait(), fresh_pcm)
        self.assertTrue(new_turn.audio.empty())

    async def test_turn_start_rejects_malformed_request_id(self) -> None:
        ws = FakeWebSocket()
        session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
        await session.handle_text(json.dumps({
            "type": "turn.start",
            "session_id": session.session_id,
            "turn_id": str(uuid.uuid4()),
            "request_id": "not-a-uuid",
            "event_id": 1,
            "mode": "companion",
            "input_mode": "ptt",
        }))
        self.assertIsNone(session.turn)
        error = json.loads(ws.sent[-1])
        self.assertEqual(error["type"], "error")
        self.assertEqual(error["code"], "request_id_invalid")

    async def test_ptt_audio_routes_to_brain_and_returns_audio(self) -> None:
        voices: list[FakeDoubao] = []

        def fake_voice_factory() -> FakeDoubao:
            voice = FakeDoubao()
            voices.append(voice)
            return voice

        original_voice = app.DoubaoDuplex
        app.DoubaoDuplex = fake_voice_factory
        try:
            ws = FakeWebSocket()
            session = app.BridgeSession(ws, "mock-device", {"companion": FakeChat()})
            await session.handle_text(
                json.dumps(
                    {
                        "type": "session.start",
                        "protocol": 1,
                        "audio": {
                            "codec": "pcm_s16le",
                            "sample_rate": 16000,
                            "channels": 1,
                            "frame_ms": 40,
                        },
                    }
                )
            )
            self.assertEqual(json.loads(ws.sent[-1])["type"], "session.ready")

            turn_id = str(uuid.uuid4())
            request_id = str(uuid.uuid4())
            await session.handle_text(
                json.dumps(
                    {
                        "type": "turn.start",
                        "session_id": session.session_id,
                        "turn_id": turn_id,
                        "event_id": 1,
                        "request_id": request_id,
                        "mode": "companion",
                        "input_mode": "ptt",
                    }
                )
            )
            active_turn = session.turn
            self.assertIsNotNone(active_turn)
            await session.handle_binary(
                bytes([1]) + uuid.UUID(turn_id).bytes + struct.pack(">I", 0)
                + (struct.pack("<h", 2048) * 640) * app.MAX_INPUT_BATCH_FRAMES
            )
            await session.handle_text(
                json.dumps(
                    {
                        "type": "turn.end",
                        "session_id": session.session_id,
                        "event_id": 2,
                        "turn_id": turn_id,
                    }
                )
            )
            await session.handle_text(
                json.dumps({
                    "type": "turn.end",
                    "session_id": session.session_id,
                    "event_id": 3,
                    "turn_id": turn_id,
                })
            )
            self.assertIsNotNone(session.turn)
            await asyncio.wait_for(session.turn.task, timeout=3)
            self.assertEqual(active_turn.audio_frame_count, app.MAX_INPUT_BATCH_FRAMES)
            self.assertEqual(active_turn.audio_packet_count, 1)
            self.assertEqual(active_turn.audio_sequence, app.MAX_INPUT_BATCH_FRAMES)
            self.assertEqual(active_turn.audio_peak, 2048)

            control_events = [json.loads(value) for value in ws.sent if isinstance(value, str)]
            self.assertEqual(
                [event["type"] for event in control_events],
                [
                    "session.ready",
                    "turn.accepted",
                    "asr.final",
                    "assistant.ack",
                    "assistant.text.delta",
                    "tts.start",
                    "tts.end",
                    "turn.completed",
                ],
            )
            turn_events = [event for event in control_events if event.get("turn_id") == turn_id]
            self.assertTrue(turn_events)
            self.assertTrue(all(event["agent_id"] == "companion" for event in turn_events))
            self.assertTrue(all(event["request_id"] == request_id for event in turn_events))
            conversation_ids = {event["conversation_id"] for event in turn_events}
            self.assertEqual(conversation_ids, {active_turn.conversation_id})
            self.assertEqual(
                active_turn.conversation_id,
                json.loads(ws.sent[0])["conversation_ids"]["companion"],
            )
            stream_ids = {event["audio_stream_id"] for event in turn_events}
            self.assertEqual(len(stream_ids), 1)
            uuid.UUID(stream_ids.pop())
            event_ids = [event["event_id"] for event in control_events]
            self.assertEqual(event_ids, sorted(set(event_ids)))
            self.assertTrue(all(event["timestamp_unix_ms"] > 0 for event in control_events))
            downlink = [value for value in ws.sent if isinstance(value, bytes)]
            self.assertEqual(len(downlink), 2)
            self.assertTrue(
                all(len(frame) == app.HEADER + app.PCM_BYTES for frame in downlink)
            )
            self.assertEqual(
                [struct.unpack(">I", frame[17:21])[0] for frame in downlink], [0, 1]
            )
            self.assertEqual(len(voices), 2)
            self.assertEqual(len(voices[0].audio_frames), 2 * app.MAX_INPUT_BATCH_FRAMES)
            self.assertEqual(voices[0].audio_commits, 1)
            self.assertEqual(voices[0].audio_mute_commits, 1)
            self.assertLess(
                voices[0].control_events.index("input_audio_buffer.commit"),
                voices[0].control_events.index("input_audio_mute.commit"),
            )
            self.assertEqual(voices[0].spoken_text, [])
            self.assertEqual(voices[1].spoken_text, ["我在听。"])
            self.assertIn("response.cancel", voices[0].control_events)
            self.assertEqual(
                session.histories[("companion", "companion")][-2:],
                [
                    {"role": "user", "content": "你好"},
                    {"role": "assistant", "content": "我在听。"},
                ],
            )
        finally:
            app.DoubaoDuplex = original_voice

    async def test_doubao_adapter_builds_documented_realtime_events(self) -> None:
        provider = DoubaoDuplex()
        socket = FakeProviderSocket()
        provider.ws = socket

        await provider.start("feiyu")
        await provider.send_audio(bytes(640))
        await provider.send_tool_result("mock-call-2", "已处理")
        await provider.interrupt()
        await provider.speak_text("大脑回复")
        await provider.close()

        events = [json.loads(raw) for raw in socket.sent]
        self.assertEqual(
            [event["type"] for event in events],
            [
                "session.create",
                "input_audio_buffer.append",
                "conversation.item.create",
                "response.cancel",
                "speech_text_buffer.commit",
                "session.close",
            ],
        )
        session = events[0]["session"]
        self.assertNotIn("tools", session)
        self.assertEqual(session["model"], "1.2.6.1")
        self.assertEqual(session["audio"]["input"]["format"], {"type": "pcm", "rate": 16000})
        self.assertEqual(session["audio"]["output"]["format"], {"type": "pcm_s16le", "rate": 24000})
        self.assertEqual(len(events[1]["audio"]), 856)  # base64 of one 20 ms PCM frame
        self.assertEqual(events[4]["text"], "大脑回复")
        self.assertEqual(
            events[2]["items"],
            [
                {
                    "call_id": "mock-call-2",
                    "role": "tool",
                    "content": [{"type": "input_text", "text": "已处理"}],
                }
            ],
        )
        self.assertTrue(socket.closed)


    async def test_continuous_mode_keeps_one_provider_session_and_routes_reply(self) -> None:
        ContinuousFakeDoubao.instances.clear()
        ws = FakeWebSocket()
        chat = CapturingChat("我在听。")
        session = app.BridgeSession(ws, "mock-device", {"companion": chat})
        stream = app.ListenStream(stream_id=str(uuid.uuid4()), ended=True)
        stream.audio.put_nowait(struct.pack("<h", 10) * app.SAMPLES)
        stream.audio.put_nowait(None)
        session.listen_stream = stream

        with mock.patch.object(app, "DoubaoDuplex", ContinuousFakeDoubao):
            task = asyncio.create_task(session.run_continuous(stream))
            try:
                async def wait_for_completed() -> None:
                    while True:
                        if any(
                            isinstance(item, str) and json.loads(item).get("type") == "turn.completed"
                            for item in ws.sent
                        ):
                            return
                        await asyncio.sleep(0.01)
                await asyncio.wait_for(wait_for_completed(), timeout=3)
            finally:
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)

        provider = ContinuousFakeDoubao.instances[-1]
        self.assertEqual(provider.connect_count, 1)
        self.assertEqual(provider.start_count, 1)
        self.assertEqual(provider.close_count, 1)
        self.assertEqual(len(provider.sent_audio), 2)
        self.assertIn("input_audio_buffer.commit", provider.sent_events)
        self.assertIn("input_audio_mute.commit", provider.sent_events)
        self.assertEqual(provider.spoken, ["我在听。"])
        events = [json.loads(item)["type"] for item in ws.sent if isinstance(item, str)]
        self.assertIn("listen.ready", events)
        self.assertIn("asr.final", events)
        self.assertIn("tts.start", events)
        self.assertIn("tts.end", events)
        self.assertIn("turn.completed", events)

    async def test_continuous_unexpected_brain_failure_keeps_speech_path_alive(self) -> None:
        ContinuousFakeDoubao.instances.clear()
        ws = FakeWebSocket()
        session = app.BridgeSession(ws, "mock-device", {"companion": UnexpectedFailingChat()})
        stream = app.ListenStream(stream_id=str(uuid.uuid4()))
        stream.audio.put_nowait(struct.pack("<h", 10) * app.SAMPLES)
        session.listen_stream = stream

        with mock.patch.object(app, "DoubaoDuplex", ContinuousFakeDoubao):
            task = asyncio.create_task(session.run_continuous(stream))
            try:
                async def wait_for_completed() -> None:
                    while True:
                        if any(
                            isinstance(item, str) and json.loads(item).get("type") == "turn.completed"
                            for item in ws.sent
                        ):
                            return
                        await asyncio.sleep(0.01)

                await asyncio.wait_for(wait_for_completed(), timeout=3)
                provider = ContinuousFakeDoubao.instances[-1]
                self.assertEqual(provider.spoken, ["我这边暂时连不上大脑，请稍后再试。"])
                self.assertFalse(task.done(), "brain failure must not close the continuous mic stream")
                event_types = [json.loads(item)["type"] for item in ws.sent if isinstance(item, str)]
                self.assertIn("listen.ready", event_types)
                self.assertIn("tts.start", event_types)
                self.assertIn("turn.completed", event_types)
                self.assertNotIn("listen.error", event_types)
            finally:
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)


class FeiyuGatewayRecoveryTest(unittest.TestCase):
    def setUp(self) -> None:
        feiyu_gateway._session["id"] = None

    def tearDown(self) -> None:
        feiyu_gateway._session["id"] = None

    def test_rejected_session_is_cleared_and_request_is_not_replayed(self) -> None:
        feiyu_gateway._session["id"] = "opaque-old-session"
        calls: list[list[str]] = []

        def fake_run(args: list[str]) -> str:
            calls.append(args)
            if "--session-id" in args:
                raise feiyu_gateway.GatewayError("session_error")
            feiyu_gateway._session["id"] = "opaque-new-session"
            return "mock answer"

        with mock.patch.object(feiyu_gateway, "_run", side_effect=fake_run):
            with self.assertRaises(feiyu_gateway.GatewayError):
                feiyu_gateway.ask("first user turn")
            self.assertIsNone(feiyu_gateway._session["id"])
            self.assertEqual(len(calls), 1)

            answer = feiyu_gateway.ask("next user turn")

        self.assertEqual(answer, "mock answer")
        self.assertEqual(calls[0], ["--session-id", "opaque-old-session", "first user turn"])
        self.assertEqual(calls[1], ["next user turn"])
        self.assertEqual(feiyu_gateway._session["id"], "opaque-new-session")

    def test_errors_are_mapped_to_bounded_categories(self) -> None:
        self.assertEqual(
            feiyu_gateway._failure_code("INVALID_SESSION_ID private text"),
            "session_error",
        )
        error = feiyu_gateway.GatewayError("session_error")
        self.assertEqual(error.safe_message, "session error")
        self.assertNotIn("private", error.safe_message)

    def test_new_session_id_is_persisted_with_private_permissions(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_directory:
            state_path = Path(temporary_directory) / "session.json"
            completed = subprocess.CompletedProcess(
                args=["dsh"],
                returncode=0,
                stdout=(
                    '{"type":"session","sessionId":"mock-session-123"}\n'
                    '{"type":"final","text":"mock answer"}\n'
                ),
                stderr="",
            )
            with mock.patch.object(feiyu_gateway, "SESSION_STATE_FILE", str(state_path)):
                with mock.patch.object(feiyu_gateway, "_env", {}):
                    with mock.patch.object(feiyu_gateway.subprocess, "run", return_value=completed):
                        self.assertEqual(feiyu_gateway._run(["mock query"]), "mock answer")
                        self.assertEqual(feiyu_gateway._load_session_id(), "mock-session-123")
                        self.assertEqual(state_path.stat().st_mode & 0o777, 0o600)

    def test_headless_failure_logs_only_bounded_diagnostics(self) -> None:
        completed = subprocess.CompletedProcess(
            args=["dsh"],
            returncode=7,
            stdout="",
            stderr="PRIVATE_PROMPT and PRIVATE_SECRET",
        )
        with mock.patch.object(feiyu_gateway, "_env", {}), \
             mock.patch.object(feiyu_gateway.subprocess, "run", return_value=completed), \
             mock.patch("sys.stderr", new_callable=io.StringIO) as captured:
            with self.assertRaises(feiyu_gateway.GatewayError) as raised:
                feiyu_gateway._run(["PRIVATE_PROMPT"])
        self.assertEqual(raised.exception.code, "headless_exit")
        self.assertIn("exit_code=7", captured.getvalue())
        self.assertIn("stderr_bytes=", captured.getvalue())
        self.assertNotIn("PRIVATE_PROMPT", captured.getvalue())
        self.assertNotIn("PRIVATE_SECRET", captured.getvalue())

    def test_clearing_rejected_session_removes_persisted_id(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_directory:
            state_path = Path(temporary_directory) / "session.json"
            with mock.patch.object(feiyu_gateway, "SESSION_STATE_FILE", str(state_path)):
                feiyu_gateway._session["id"] = "mock-session-123"
                feiyu_gateway._save_session_id("mock-session-123")
                feiyu_gateway._clear_session_id()
                self.assertIsNone(feiyu_gateway._session["id"])
                self.assertFalse(state_path.exists())


if __name__ == "__main__":
    unittest.main()
