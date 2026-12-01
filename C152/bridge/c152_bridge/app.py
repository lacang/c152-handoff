"""WSS session handler. Audio is streamed in bounded queues and never persisted."""

from __future__ import annotations

import asyncio
import json
import logging
import os
import secrets
import struct
import time
import uuid
from dataclasses import dataclass, field
from typing import AsyncIterator

from websockets.asyncio.server import ServerConnection, serve
from websockets.datastructures import Headers
from websockets.http11 import Request, Response
from websockets.exceptions import ConnectionClosed

from .providers import ASREvent, HermesChat, ProviderNotConfigured, create_asr, create_tts

LOG = logging.getLogger("c152_bridge")
RATE = 16_000
FRAME_MS = 40
SAMPLES = RATE * FRAME_MS // 1000
PCM_BYTES = SAMPLES * 2
HEADER = 21
MAX_TEXT = 32_768
QUEUE_FRAMES = 16


def _tokens() -> dict[str, str]:
    raw = os.environ.get("C152_DEVICE_TOKENS_JSON", "")
    try:
        parsed = json.loads(raw)
        if isinstance(parsed, dict):
            return {str(device): str(token) for device, token in parsed.items() if token}
    except json.JSONDecodeError:
        pass
    return {}


TOKENS = _tokens()
ACTIVE_DEVICES: set[str] = set()
ACTIVE_DEVICES_LOCK = asyncio.Lock()
ASR_PROVIDER = None
TTS_PROVIDER = None


def _auth_ok(connection: ServerConnection, device_id: str) -> bool:
    supplied = connection.request.headers.get("Authorization", "")
    if not isinstance(device_id, str) or not device_id:
        return False
    expected = TOKENS.get(device_id, "")
    prefix = "Bearer "
    if not supplied.startswith(prefix) or not expected:
        return False
    return secrets.compare_digest(supplied[len(prefix):], expected)


def _json(message: dict) -> str:
    return json.dumps(message, ensure_ascii=False, separators=(",", ":"))


def _control(kind: str, session_id: str, event_id: int, turn_id: str = "", **extra) -> str:
    body = {
        "type": kind,
        "session_id": session_id,
        "event_id": event_id,
        "timestamp_ms": int(time.monotonic() * 1000),
    }
    if turn_id:
        body["turn_id"] = turn_id
    body.update(extra)
    return _json(body)


def _audio_header(kind: int, turn_id: str, sequence: int) -> bytes:
    return bytes((kind,)) + uuid.UUID(turn_id).bytes + struct.pack(">I", sequence)


@dataclass
class Turn:
    turn_id: str
    input_mode: str
    mode: str
    audio: asyncio.Queue[bytes | None] = field(
        default_factory=lambda: asyncio.Queue(maxsize=QUEUE_FRAMES)
    )
    task: asyncio.Task | None = None
    cancelled: asyncio.Event = field(default_factory=asyncio.Event)
    audio_sequence: int = 0
    tts_sequence: int = 0
    final_text: str = ""


class BridgeSession:
    def __init__(self, ws: ServerConnection, device_id: str, asr, tts, hermes) -> None:
        self.ws = ws
        self.device_id = device_id
        self.asr = asr
        self.tts = tts
        self.hermes = hermes
        self.session_id = str(uuid.uuid4())
        self.turn: Turn | None = None
        self.event_id = 0
        self.last_client_event_id = -1
        self.mode = "auto"
        self.history: list[dict[str, str]] = []
        self.closed = False
        self.send_lock = asyncio.Lock()

    async def send_json(self, kind: str, turn_id: str = "", **extra) -> None:
        self.event_id += 1
        data = _control(kind, self.session_id, self.event_id, turn_id, **extra)
        async with self.send_lock:
            await self.ws.send(data)

    async def cancel_turn(self, reason: str, acknowledge: bool = True) -> None:
        current = self.turn
        if current is None:
            return
        current.cancelled.set()
        if current.task and not current.task.done():
            current.task.cancel()
            try:
                await current.task
            except (asyncio.CancelledError, Exception):
                pass
        self.turn = None
        if acknowledge:
            await self.send_json("turn.cancelled", current.turn_id, reason=reason)

    async def handle_text(self, raw: str) -> None:
        if len(raw) > MAX_TEXT:
            await self.send_json("error", code="message_too_large", recoverable=False)
            return
        try:
            message = json.loads(raw)
        except json.JSONDecodeError:
            await self.send_json("error", code="invalid_json", recoverable=False)
            return
        if not isinstance(message, dict):
            await self.send_json("error", code="invalid_message", recoverable=False)
            return
        kind = message.get("type")
        if kind != "session.start":
            if message.get("session_id") != self.session_id:
                await self.send_json("error", code="session_mismatch", recoverable=True)
                return
            try:
                client_event_id = int(message["event_id"])
            except (KeyError, TypeError, ValueError):
                await self.send_json("error", code="event_id_missing", recoverable=True)
                return
            if client_event_id <= self.last_client_event_id:
                # Repeated event IDs are idempotent; stale events are ignored.
                return
            self.last_client_event_id = client_event_id
        if kind == "session.start":
            if message.get("protocol") != 1:
                await self.send_json("error", code="protocol_unsupported", recoverable=False)
                await self.ws.close(code=1002, reason="protocol unsupported")
                return
            audio = message.get("audio") or {}
            if (audio.get("codec"), audio.get("sample_rate"), audio.get("channels"), audio.get("frame_ms")) != (
                "pcm_s16le", RATE, 1, FRAME_MS
            ):
                await self.send_json("error", code="audio_format_unsupported", recoverable=False)
                await self.ws.close(code=1002, reason="audio format unsupported")
                return
            await self.send_json(
                "session.ready", protocol=1, supported_modes=["auto", "work", "companion"],
                providers={"asr": True, "tts": True, "hermes": True},
            )
        elif kind == "mode.set":
            mode = message.get("mode")
            if mode not in ("auto", "work", "companion"):
                await self.send_json("error", code="mode_invalid", recoverable=True)
                return
            self.mode = mode
            await self.send_json("mode.updated", mode=mode)
        elif kind == "turn.start":
            if self.turn is not None:
                await self.send_json("error", code="turn_already_active", recoverable=True)
                return
            turn_id = message.get("turn_id", "")
            try:
                uuid.UUID(turn_id)
            except (ValueError, TypeError):
                await self.send_json("error", code="turn_id_invalid", recoverable=True)
                return
            input_mode = message.get("input_mode", "ptt")
            mode = message.get("mode", self.mode)
            if input_mode not in ("ptt", "vad") or mode not in ("auto", "work", "companion"):
                await self.send_json("error", code="turn_options_invalid", recoverable=True)
                return
            turn = Turn(turn_id=turn_id, input_mode=input_mode, mode=mode)
            self.turn = turn
            turn.task = asyncio.create_task(self.run_turn(turn), name=f"turn:{turn_id}")
            await self.send_json("turn.accepted", turn_id)
        elif kind == "turn.end":
            turn = self.turn
            if turn and message.get("turn_id") == turn.turn_id:
                try:
                    turn.audio.put_nowait(None)
                except asyncio.QueueFull:
                    await self.send_json("error", turn.turn_id, code="audio_backpressure", recoverable=True)
                    await self.cancel_turn("audio_backpressure")
        elif kind == "turn.interrupt":
            await self.cancel_turn("user_interrupt")
        elif kind == "listen.mode.set":
            mode = message.get("mode")
            if mode == "ptt":
                await self.send_json("listen.mode.updated", mode="ptt")
            elif mode == "continuous":
                # Never acknowledge a mode whose device-side VAD path isn't present.
                await self.send_json("error", code="continuous_mode_not_implemented", recoverable=True)
            else:
                await self.send_json("error", code="listen_mode_invalid", recoverable=True)
        else:
            await self.send_json("error", code="message_type_unknown", recoverable=True)

    async def handle_binary(self, payload: bytes) -> None:
        if len(payload) != HEADER + PCM_BYTES or payload[0] != 1:
            await self.send_json("error", code="audio_frame_invalid", recoverable=True)
            return
        turn = self.turn
        if turn is None:
            await self.send_json("error", code="turn_missing", recoverable=True)
            return
        if payload[1:17] != uuid.UUID(turn.turn_id).bytes:
            await self.send_json("error", turn.turn_id, code="audio_stale_turn", recoverable=True)
            return
        seq = struct.unpack(">I", payload[17:21])[0]
        if seq != turn.audio_sequence:
            await self.send_json("error", turn.turn_id, code="audio_sequence_invalid", recoverable=True)
            await self.cancel_turn("audio_sequence_invalid")
            return
        turn.audio_sequence += 1
        try:
            turn.audio.put_nowait(payload[HEADER:])
        except asyncio.QueueFull:
            await self.send_json("error", turn.turn_id, code="audio_backpressure", recoverable=True)
            await self.cancel_turn("audio_backpressure")

    async def run_turn(self, turn: Turn) -> None:
        try:
            events = self.asr.transcribe(self.audio_frames(turn))
            async for event in events:
                if turn.cancelled.is_set():
                    return
                if event.kind == "partial":
                    await self.send_json("asr.partial", turn.turn_id, text=event.text)
                elif event.kind == "final":
                    turn.final_text = event.text.strip()
            if turn.cancelled.is_set():
                return
            if not turn.final_text:
                await self.send_json("turn.error", turn.turn_id, code="asr_empty", recoverable=True)
                return
            await self.send_json("asr.final", turn.turn_id, text=turn.final_text)
            await self.send_json("assistant.ack", turn.turn_id, text="收到，我在听。")
            self.history.append({"role": "user", "content": turn.final_text})
            await self.reply(turn)
        except asyncio.CancelledError:
            raise
        except ProviderNotConfigured as exc:
            LOG.error("provider unavailable device=%s reason=%s", self.device_id, str(exc))
            await self.send_json("turn.error", turn.turn_id, code="provider_unavailable", recoverable=True)
        except Exception:
            LOG.exception("turn failed device=%s turn=%s", self.device_id, turn.turn_id)
            try:
                await self.send_json("turn.error", turn.turn_id, code="turn_failed", recoverable=True)
            except ConnectionClosed:
                pass
        finally:
            if self.turn is turn:
                self.turn = None

    async def audio_frames(self, turn: Turn) -> AsyncIterator[bytes]:
        while not turn.cancelled.is_set():
            frame = await turn.audio.get()
            if frame is None:
                return
            yield frame

    async def reply(self, turn: Turn) -> None:
        full_text = ""
        sentence = ""
        await self.send_json("tts.start", turn.turn_id, codec="pcm_s16le", sample_rate=RATE, channels=1, frame_ms=FRAME_MS)
        async for fragment in self.hermes.stream(self.history, turn.mode):
            if turn.cancelled.is_set():
                return
            full_text += fragment
            sentence += fragment
            await self.send_json("assistant.text.delta", turn.turn_id, text=fragment)
            if len(sentence) >= 48 or any(mark in sentence for mark in "。！？.!?\n"):
                await self.speak_sentence(turn, sentence)
                sentence = ""
        if sentence:
            await self.speak_sentence(turn, sentence)
        if full_text:
            self.history.append({"role": "assistant", "content": full_text[-12_000:]})
            self.history = self.history[-16:]
        await self.send_json("tts.end", turn.turn_id)
        await self.send_json("turn.completed", turn.turn_id, text=full_text)

    async def speak_sentence(self, turn: Turn, text: str) -> None:
        frame_buffer = bytearray()
        async for chunk in self.tts.synthesize(text):
            if turn.cancelled.is_set():
                return
            frame_buffer.extend(chunk)
            while len(frame_buffer) >= PCM_BYTES:
                pcm = bytes(frame_buffer[:PCM_BYTES])
                del frame_buffer[:PCM_BYTES]
                if turn.cancelled.is_set():
                    return
                header = _audio_header(2, turn.turn_id, turn.tts_sequence)
                turn.tts_sequence += 1
                async with self.send_lock:
                    await self.ws.send(header + pcm)
                # Keep device's bounded audio queue from turning into a burst
                # buffer; one 40 ms frame per media interval is its playback clock.
                await asyncio.sleep(FRAME_MS / 1000)
        # Pad only the last short TTS frame. Empty synthesis is a provider error.
        if frame_buffer:
            pcm = bytes(frame_buffer) + bytes(PCM_BYTES - len(frame_buffer))
            async with self.send_lock:
                await self.ws.send(_audio_header(2, turn.turn_id, turn.tts_sequence) + pcm)
                turn.tts_sequence += 1
            await asyncio.sleep(FRAME_MS / 1000)

    async def run(self) -> None:
        try:
            async for message in self.ws:
                if isinstance(message, str):
                    await self.handle_text(message)
                else:
                    await self.handle_binary(message)
        except ConnectionClosed:
            pass
        finally:
            self.closed = True
            await self.cancel_turn("device_disconnected", acknowledge=False)


async def handler(ws: ServerConnection) -> None:
    if ws.request.path != "/c152/v1/stream":
        await ws.close(code=1008, reason="unknown route")
        return
    # Device identity is in session.start, so defer auth but enforce a short deadline.
    try:
        first = await asyncio.wait_for(ws.recv(), timeout=5)
        if not isinstance(first, str):
            await ws.close(code=1002, reason="session.start required")
            return
        message = json.loads(first)
        if not isinstance(message, dict):
            await ws.close(code=1002, reason="session.start required")
            return
        device_id = message.get("device_id", "")
        if message.get("type") != "session.start" or not _auth_ok(ws, device_id):
            await ws.close(code=1008, reason="device authentication failed")
            return
        async with ACTIVE_DEVICES_LOCK:
            if device_id in ACTIVE_DEVICES:
                await ws.close(code=1013, reason="device session already active")
                return
            ACTIVE_DEVICES.add(device_id)
        if ASR_PROVIDER is None or TTS_PROVIDER is None:
            await ws.close(code=1011, reason="voice providers unavailable")
            return
        session = BridgeSession(ws, device_id, ASR_PROVIDER, TTS_PROVIDER, HermesChat())
        await session.handle_text(first)
        await session.run()
    except (asyncio.TimeoutError, json.JSONDecodeError, ProviderNotConfigured, KeyError, ValueError) as exc:
        LOG.warning("session rejected reason=%s", type(exc).__name__)
        await ws.close(code=1008, reason="session setup failed")
    finally:
        if "device_id" in locals():
            async with ACTIVE_DEVICES_LOCK:
                ACTIVE_DEVICES.discard(device_id)


def process_request(connection: ServerConnection, request: Request) -> Response | None:
    if request.path != "/healthz":
        return None
    # Minimal, unauthenticated local health response. No provider URL or secret leaks.
    return Response(
        200,
        "OK",
        Headers([("Content-Type", "application/json"), ("Cache-Control", "no-store")]),
        b'{"status":"ok","service":"c152-bridge","providers":"configured"}',
    )


async def main() -> None:
    logging.basicConfig(level=os.environ.get("LOG_LEVEL", "INFO"), format="%(asctime)s %(levelname)s %(name)s %(message)s")
    host = os.environ.get("C152_BIND_HOST", "127.0.0.1")
    port = int(os.environ.get("C152_BIND_PORT", "8765"))
    if host not in ("127.0.0.1", "::1", "localhost"):
        raise RuntimeError("Bridge must bind to loopback; use the existing HTTPS reverse proxy")
    if not TOKENS:
        raise RuntimeError("C152_DEVICE_TOKENS_JSON must contain at least one per-device token")
    if not os.environ.get("HERMES_API_KEY") or not os.environ.get("HERMES_BASE_URL"):
        raise RuntimeError("HERMES_BASE_URL and HERMES_API_KEY are required")
    # Import factories at startup to fail early instead of accepting a session
    # that cannot transcribe or synthesize speech.
    global ASR_PROVIDER, TTS_PROVIDER
    ASR_PROVIDER = create_asr()
    TTS_PROVIDER = create_tts()
    async with serve(
        handler,
        host,
        port,
        max_size=MAX_TEXT,
        max_queue=8,
        ping_interval=20,
        ping_timeout=20,
        process_request=process_request,
    ):
        LOG.info("bridge listening on loopback port=%d route=/c152/v1/stream", port)
        await asyncio.Future()


if __name__ == "__main__":
    asyncio.run(main())
