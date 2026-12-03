"""Doubao Seeduplex realtime speech session used by the three chat brains."""

from __future__ import annotations

import asyncio
import base64
import binascii
from collections import deque
import json
import os
import re
from typing import Any

from websockets.asyncio.client import ClientConnection, connect

from .providers import ProviderNotConfigured


DEFAULT_ENDPOINT = "wss://openspeech.bytedance.com/api/v3/duplex/realtime/dialogue"
DEFAULT_MODEL = "1.2.6.1"
DEFAULT_VOICE = "zh_female_vv_jupiter_bigtts"


# Seeduplex used only as the speech layer (ASR + TTS); an external brain answers.
PIPELINE_INSTRUCTIONS = (
    "你是一个中文语音输入输出层。用户内容由设备当前选定的大脑处理；"
    "不要自行回答用户，也不要编造大脑结果。用户说话时不要插话。"
)

# Seeduplex answers by itself (end-to-end) as the 日常陪伴 companion. The persona
# mirrors the companion system prompt used by the text brain in providers.py.
COMPANION_E2E_INSTRUCTIONS = (
    "你是 C152 设备上的日常陪伴助手，用自然、温暖、口语化的中文聊天。"
    "每次回答控制在一到三句话、不超过六十个字，不要列清单，不要长篇大论；"
    "只有用户明确要求详细讲解时才多说几句。"
    "回答时可先用简短自然的话承接用户，例如“嗯”或“好”，不要每轮机械重复。"
    "用户说话时不要抢话；等本轮语音结束后再回答。"
    "如果上一条回答被用户打断，请承接已经说出的部分继续，不要从头重复。"
    "你只负责聊天、关系上下文和陪伴；不要替用户分配、创建或声称已提交工作任务。"
    "如果用户要求执行工作，坦率说明当前在陪伴模式，并建议用户说“切到大肥鱼”或“切到hermes”；"
    "不得暗示已经转交、后台运行或取得任务进度。"
)


def build_instructions(mode: str, e2e: bool, history: list[dict[str, str]] | None = None) -> str:
    """Session instructions for the current brain; ``e2e`` selects native answering."""
    if not e2e:
        return f"{PIPELINE_INSTRUCTIONS}当前对话模式为 {mode}。"
    text = COMPANION_E2E_INSTRUCTIONS
    lines: list[str] = []
    for item in (history or [])[-6:]:
        role = "用户" if item.get("role") == "user" else "你"
        content = str(item.get("content", "")).strip().replace("\n", " ")[:80]
        if content:
            lines.append(f"{role}：{content}")
    if lines:
        text += "近期对话（仅用于承接，不要复述）：" + " / ".join(lines)
    return text[:3000]


class DoubaoRealtimeError(RuntimeError):
    """Provider rejected an event; retain only safe correlation metadata."""

    def __init__(
        self,
        code: str,
        log_id: str = "",
        phase: str = "unknown",
        error_type: str = "",
        param: str = "",
        event_id: str = "",
    ) -> None:
        self.code = re.sub(r"[^A-Za-z0-9_.-]", "_", code)[:64] if code else "provider_error"
        self.log_id = re.sub(r"[^A-Za-z0-9_.-]", "_", log_id)[:96] if log_id else ""
        self.phase = re.sub(r"[^A-Za-z0-9_.-]", "_", phase)[:32] if phase else "unknown"
        self.error_type = re.sub(r"[^A-Za-z0-9_.-]", "_", error_type)[:48] if error_type else ""
        self.param = re.sub(r"[^A-Za-z0-9_.-]", "_", param)[:96] if param else ""
        self.event_id = re.sub(r"[^A-Za-z0-9_.-]", "_", event_id)[:96] if event_id else ""
        super().__init__(f"Doubao realtime error code={self.code} phase={self.phase}")


class DoubaoDuplex:
    """One authenticated Seeduplex WebSocket. Audio is never written to disk."""

    def __init__(self) -> None:
        self.api_key = os.environ.get("DOUBAO_API_KEY", "")
        self.endpoint = os.environ.get("DOUBAO_REALTIME_URL", DEFAULT_ENDPOINT)
        self.model = os.environ.get("DOUBAO_DUPLEX_MODEL", DEFAULT_MODEL)
        self.voice = os.environ.get("DOUBAO_VOICE", DEFAULT_VOICE)
        # A silent realtime provider should fail fast enough to give the user
        # a visible retry path; this is an inactivity timeout between events.
        self.timeout = float(os.environ.get("DOUBAO_TIMEOUT_SECONDS", "45"))
        self.ws: ClientConnection | None = None
        self.pending_events: deque[dict[str, Any]] = deque()
        self.event_id = 0
        self.log_id = ""
        self.phase = "connect"

    def _event(self, kind: str, **fields: Any) -> str:
        self.event_id += 1
        return json.dumps({"type": kind, "event_id": f"c152_{self.event_id}", **fields},
                          ensure_ascii=False, separators=(",", ":"))

    async def connect(self) -> None:
        if not self.api_key:
            raise ProviderNotConfigured("Doubao realtime API key is missing")
        self.ws = await connect(
            self.endpoint,
            additional_headers={"X-Api-Key": self.api_key},
            open_timeout=10,
            close_timeout=3,
            ping_interval=20,
            ping_timeout=20,
            max_size=2 * 1024 * 1024,
        )
        response = getattr(self.ws, "response", None)
        headers = getattr(response, "headers", None)
        if headers is not None:
            self.log_id = str(headers.get("X-Tt-Logid", ""))
        self.phase = "session_create"

    async def send(self, kind: str, **fields: Any) -> None:
        if self.ws is None:
            raise DoubaoRealtimeError("socket_not_open", self.log_id, self.phase)
        await self.ws.send(self._event(kind, **fields))

    async def _receive_wire(self, *, timeout: float | None = None) -> dict[str, Any]:
        if self.ws is None:
            raise DoubaoRealtimeError("socket_not_open", self.log_id, self.phase)
        try:
            if timeout is None:
                # Continuous Seeduplex can remain idle while the device mic is open.
                # WebSocket ping/pong detects dead transports without expiring idle sessions.
                raw = await self.ws.recv()
            else:
                raw = await asyncio.wait_for(self.ws.recv(), timeout=timeout)
        except asyncio.TimeoutError as exc:
            raise DoubaoRealtimeError("receive_timeout", self.log_id, self.phase) from exc
        if not isinstance(raw, str):
            raise DoubaoRealtimeError("non_json_frame", self.log_id, self.phase)
        try:
            event = json.loads(raw)
        except json.JSONDecodeError as exc:
            raise DoubaoRealtimeError("invalid_json", self.log_id, self.phase) from exc
        if not isinstance(event, dict):
            raise DoubaoRealtimeError("invalid_event", self.log_id, self.phase)
        if event.get("type") in ("error", "session.failed"):
            error = event.get("error") or {}
            code = error.get("code", "provider_error") if isinstance(error, dict) else "provider_error"
            error_type = error.get("type", "") if isinstance(error, dict) else ""
            param = error.get("param", "") if isinstance(error, dict) else ""
            event_id = error.get("event_id", "") if isinstance(error, dict) else ""
            event_log_id = ""
            if isinstance(error, dict):
                event_log_id = error.get("log_id", error.get("logid", ""))
            if not event_log_id:
                event_log_id = event.get("log_id", event.get("logid", self.log_id))
            raise DoubaoRealtimeError(
                str(code), str(event_log_id), self.phase,
                str(error_type), str(param or ""), str(event_id or event.get("event_id", "")),
            )
        return event

    async def receive(self, continuous: bool = False) -> dict[str, Any]:
        # ``continuous`` is accepted for the always-on listener; both modes wait
        # without an inactivity timeout (ping/pong detects dead transports).
        if self.pending_events:
            return self.pending_events.popleft()
        return await self._receive_wire()

    def _session_body(self, instructions: str) -> dict[str, Any]:
        return {
            "model": self.model,
            "instructions": instructions,
            "audio": {
                "input": {"format": {"type": "pcm", "rate": 16000}},
                "output": {
                    "format": {"type": "pcm_s16le", "rate": 24000},
                    "voice": self.voice,
                    "speed": 0,
                    "loudness": 0,
                },
            },
        }

    async def start(self, mode: str, instructions: str | None = None) -> None:
        self.phase = "session_create"
        if instructions is None:
            instructions = build_instructions(mode, False)
        await self.send(
            "session.create",
            session=self._session_body(instructions),
            extension={"asr": {}, "tts": {}, "dialog": {}},
        )
        while True:
            event = await self.receive()
            if event.get("type") == "session.created":
                self.phase = "audio_upload"
                break

    async def update_instructions(self, instructions: str) -> None:
        """Change persona/answering policy mid-session (brain switch)."""
        await self.send("session.update", session=self._session_body(instructions))

    async def send_audio(self, pcm20ms: bytes) -> None:
        # Seeduplex requires 20 ms / 640-byte frames at 16 kHz, paced in real time.
        self.phase = "audio_upload"
        await self.send("input_audio_buffer.append", audio=base64.b64encode(pcm20ms).decode("ascii"))

    async def send_tool_result(self, call_id: str, text: str) -> None:
        await self.send_tool_results([call_id], text)

    async def send_tool_results(self, call_ids: list[str], text: str) -> None:
        await self.send(
            "conversation.item.create",
            items=[{
                "call_id": call_id,
                "role": "tool",
                "content": [{"type": "input_text", "text": text[:12000]}],
            } for call_id in call_ids],
        )

    async def interrupt(self) -> None:
        if self.ws is not None:
            await self.send("response.cancel")

    async def wait_for_response_cancelled(self, timeout: float = 3.0) -> str:
        """Drain the canceled native response before injecting brain speech."""
        if self.ws is None:
            raise DoubaoRealtimeError("socket_not_open", self.log_id, self.phase)
        deadline = asyncio.get_running_loop().time() + timeout
        deferred: list[dict[str, Any]] = []
        try:
            while True:
                remaining = deadline - asyncio.get_running_loop().time()
                if remaining <= 0:
                    raise DoubaoRealtimeError("response_cancel_timeout", self.log_id, self.phase)
                # Read directly from the socket here: using receive() would
                # replay a deferred ASR event and prevent us reaching the ack.
                event = await asyncio.wait_for(self._receive_wire(), timeout=remaining)
                kind = event.get("type", "")
                if kind in ("response.canceled", "response.done"):
                    return kind
                # The native answer is canceled/discarded, but ASR and other
                # non-answer events can arrive between output and cancel ack.
                # Preserve their order for the normal Bridge event loop.
                if not kind.startswith("response.output_") and kind != "response.function_call_arguments.done":
                    deferred.append(event)
                    if len(deferred) > 64:
                        raise DoubaoRealtimeError("response_cancel_event_overflow", self.log_id, self.phase)
        finally:
            self.pending_events.extend(deferred)

    async def speak_text(self, text: str) -> None:
        """Ask Seeduplex to synthesize the selected brain's exact response."""
        text = text.strip()
        if not text:
            raise DoubaoRealtimeError("empty_speech_text", self.log_id, self.phase)
        self.phase = "tts_submission"
        # This is direct text-to-speech for an external brain's answer, not a
        # replacement of an in-flight Seeduplex answer. Use the documented
        # speech_text_buffer.commit event for explicitly supplied speech text.
        await self.send("speech_text_buffer.commit", text=text[:12000])

    async def close(self) -> None:
        if self.ws is not None:
            try:
                await self.send("session.close")
                # The provider requires an acknowledged session close before
                # the transport is torn down. Bound the wait so a dead provider
                # cannot hold the Bridge turn open indefinitely.
                loop = asyncio.get_running_loop()
                deadline = loop.time() + min(2.0, max(0.1, self.timeout))
                for _ in range(8):
                    remaining = deadline - loop.time()
                    if remaining <= 0:
                        break
                    try:
                        raw = await asyncio.wait_for(self.ws.recv(), timeout=remaining)
                    except Exception:
                        break
                    if not isinstance(raw, str):
                        continue
                    try:
                        event = json.loads(raw)
                    except json.JSONDecodeError:
                        continue
                    if isinstance(event, dict) and event.get("type") in (
                        "session.closed", "session.failed"
                    ):
                        break
            except Exception:
                pass
            await self.ws.close()
            self.ws = None
