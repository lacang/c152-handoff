"""WSS session handler. Audio is streamed in bounded queues and never persisted."""

from __future__ import annotations

import asyncio
import base64
import binascii
import json
import logging
import math
import os
import secrets
import sqlite3
import stat
import struct
import time
import uuid
from array import array
from dataclasses import dataclass, field

from websockets.asyncio.server import ServerConnection, serve
from websockets.datastructures import Headers
from websockets.http11 import Request, Response
from websockets.exceptions import ConnectionClosed

from .providers import (
    DSHHeadlessChat,
    FeiyuGatewayChat,
    OpenAIChat,
    ProviderNotConfigured,
    ProviderRequestError,
)
from .doubao_voice import DoubaoDuplex, DoubaoRealtimeError

LOG = logging.getLogger("c152_bridge")
DIAGNOSTIC_EVENTS = frozenset({
    "session.ready", "turn.accepted", "asr.final", "tts.start", "tts.end",
    "turn.completed", "turn.cancelled", "turn.error", "error",
})
RATE = 16_000
FRAME_MS = 40
SAMPLES = RATE * FRAME_MS // 1000
PCM_BYTES = SAMPLES * 2
HEADER = 21
MAX_TEXT = 32_768
# A 16-frame device packet is a 640 ms burst. Keep several packets of bounded
# headroom and let asyncio apply TCP back-pressure instead of dropping a whole
# conversational turn when the provider's real-time pacing briefly lags.
QUEUE_FRAMES = 64
UPLOAD_DRAIN_TIMEOUT_SECONDS = 5.0
MAX_INPUT_BATCH_FRAMES = 16
CHAT_LABELS = {"companion": "日常陪伴", "feiyu": "大肥鱼", "hermes": "Hermes"}
CHAT_COMMANDS = {
    "切到日常陪伴": "companion",
    "切到陪伴模式": "companion",
    "切到大肥鱼": "feiyu",
    "切到大肥鱼模式": "feiyu",
    "切到hermes": "hermes",
    "切回hermes": "hermes",
}


class TurnProtocolError(RuntimeError):
    """A safe, fixed diagnostic code for Bridge-side Realtime protocol failures."""

    def __init__(self, code: str) -> None:
        self.code = code
        super().__init__(code)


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
HISTORY_TTL_SECONDS = 30 * 24 * 60 * 60
DeviceHistory = dict[tuple[str, str], list[dict[str, str]]]
DEVICE_HISTORY: dict[str, tuple[float, DeviceHistory]] = {}
MEMORY_DB = os.environ.get(
    "C152_MEMORY_DB",
    os.path.expanduser("~/.local/share/c152-bridge/memory.sqlite3"),
)


def _memory_connection() -> sqlite3.Connection:
    directory = os.path.dirname(MEMORY_DB)
    os.makedirs(directory, mode=0o700, exist_ok=True)
    os.chmod(directory, 0o700)
    connection = sqlite3.connect(MEMORY_DB, timeout=3)
    os.chmod(MEMORY_DB, stat.S_IRUSR | stat.S_IWUSR)
    connection.execute(
        "CREATE TABLE IF NOT EXISTS conversation_memory ("
        "device_id TEXT NOT NULL, model TEXT NOT NULL, mode TEXT NOT NULL, "
        "messages TEXT NOT NULL, updated_at REAL NOT NULL, "
        "PRIMARY KEY(device_id, model, mode))"
    )
    connection.execute(
        "DELETE FROM conversation_memory WHERE updated_at < ?",
        (time.time() - HISTORY_TTL_SECONDS,),
    )
    return connection


def _load_persistent_history(device_id: str) -> DeviceHistory:
    with _memory_connection() as connection:
        rows = connection.execute(
            "SELECT model, mode, messages FROM conversation_memory WHERE device_id = ?",
            (device_id,),
        ).fetchall()
    history = {}
    for model, mode, messages in rows:
        try:
            history[(model, mode)] = json.loads(messages)
        except json.JSONDecodeError:
            continue
    return history


def _save_persistent_history(device_id: str, history: DeviceHistory) -> None:
    now = time.time()
    with _memory_connection() as connection:
        connection.execute("DELETE FROM conversation_memory WHERE device_id = ?", (device_id,))
        connection.executemany(
            "INSERT INTO conversation_memory(device_id, model, mode, messages, updated_at) VALUES (?, ?, ?, ?, ?)",
            [(device_id, model, mode, json.dumps(messages, ensure_ascii=False), now)
             for (model, mode), messages in history.items() if messages],
        )


def _delete_persistent_history(device_id: str) -> None:
    with _memory_connection() as connection:
        connection.execute("DELETE FROM conversation_memory WHERE device_id = ?", (device_id,))


def history_for_device(device_id: str) -> DeviceHistory:
    now = time.monotonic()
    for name, (expires, _) in list(DEVICE_HISTORY.items()):
        if expires <= now and name not in ACTIVE_DEVICES:
            del DEVICE_HISTORY[name]
    cached = DEVICE_HISTORY.get(device_id)
    if cached and cached[0] > now:
        return cached[1]
    return _load_persistent_history(device_id)
DOUBAO_CONFIGURED = False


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
        "timestamp_unix_ms": int(time.time() * 1000),
    }
    if turn_id:
        body["turn_id"] = turn_id
    body.update(extra)
    return _json(body)


def _audio_header(kind: int, turn_id: str, sequence: int) -> bytes:
    return bytes((kind,)) + uuid.UUID(turn_id).bytes + struct.pack(">I", sequence)


def _pcm24k_to_16k(raw: bytes) -> bytes:
    """Linearly resample signed little-endian PCM16 from 24 kHz to 16 kHz."""
    usable = len(raw) - (len(raw) % 2)
    if usable == 0:
        return b""
    source = array("h")
    source.frombytes(raw[:usable])
    if struct.pack("=H", 1) != struct.pack("<H", 1):
        source.byteswap()
    output = array("h")
    output_count = (len(source) * 2) // 3
    for index in range(output_count):
        position_numerator = index * 3
        left = position_numerator // 2
        fraction = 0.5 if position_numerator % 2 else 0.0
        right = min(left + (1 if fraction else 0), len(source) - 1)
        sample = int(source[left] * (1.0 - fraction) + source[right] * fraction)
        output.append(max(-32768, min(32767, sample)))
    if struct.pack("=H", 1) != struct.pack("<H", 1):
        output.byteswap()
    return output.tobytes()


@dataclass
class Turn:
    turn_id: str
    input_mode: str
    mode: str
    request_id: str = field(default_factory=lambda: str(uuid.uuid4()))
    audio_stream_id: str = field(default_factory=lambda: str(uuid.uuid4()))
    conversation_id: str = ""
    audio: asyncio.Queue[bytes | None] = field(
        default_factory=lambda: asyncio.Queue(maxsize=QUEUE_FRAMES + 1)
    )
    audio_ended: bool = False
    task: asyncio.Task | None = None
    cancelled: asyncio.Event = field(default_factory=asyncio.Event)
    audio_sequence: int = 0
    audio_frame_count: int = 0
    audio_packet_count: int = 0
    audio_peak: int = 0
    audio_sum_squares: int = 0
    audio_sample_count: int = 0
    audio_first_received_at: float = 0.0
    audio_last_received_at: float = 0.0
    provider_audio_first_sent_at: float = 0.0
    provider_audio_last_sent_at: float = 0.0
    provider_audio_chunk_count: int = 0
    tts_audio_frame_count: int = 0
    tts_audio_byte_count: int = 0
    provider_commit_at: float = 0.0
    tts_sequence: int = 0
    final_text: str = ""


@dataclass
class ListenStream:
    """One continuous device microphone stream and one persistent Seeduplex session."""

    stream_id: str
    audio: asyncio.Queue[bytes | None] = field(
        default_factory=lambda: asyncio.Queue(maxsize=QUEUE_FRAMES + 1)
    )
    task: asyncio.Task | None = None
    ended: bool = False
    sequence: int = 0
    cancelled: asyncio.Event = field(default_factory=asyncio.Event)


class BridgeSession:
    def __init__(self, ws: ServerConnection, device_id: str, chats, histories: DeviceHistory | None = None) -> None:
        self.ws = ws
        self.device_id = device_id
        self.chats = chats
        self.session_id = str(uuid.uuid4())
        self.turn: Turn | None = None
        self.listen_stream: ListenStream | None = None
        self.event_id = 0
        self.last_client_event_id = -1
        self.mode = "companion"
        self.histories = histories if histories is not None else {}
        self.closed = False
        self.send_lock = asyncio.Lock()

    def conversation_id_for(self, mode: str) -> str:
        """Return the stable, device-scoped conversation ID for one workbench."""
        return str(uuid.uuid5(uuid.NAMESPACE_URL, f"c152:{self.device_id}:{mode}"))

    async def send_json(self, kind: str, turn_id: str = "", **extra) -> None:
        self.event_id += 1
        turn = self.turn if self.turn is not None and self.turn.turn_id == turn_id else None
        if turn is not None:
            extra.setdefault("agent_id", turn.mode)
            extra.setdefault("request_id", turn.request_id)
            extra.setdefault("audio_stream_id", turn.audio_stream_id)
            extra.setdefault("conversation_id", turn.conversation_id)
        data = _control(kind, self.session_id, self.event_id, turn_id, **extra)
        async with self.send_lock:
            await self.ws.send(data)
        if kind in DIAGNOSTIC_EVENTS:
            LOG.info(
                "device_event name=%s session=%s turn=%r code=%r",
                kind, self.session_id, turn_id, extra.get("code", extra.get("reason", "")),
            )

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
        try:
            if acknowledge:
                await self.send_json("turn.cancelled", current.turn_id, reason=reason)
        finally:
            self.turn = None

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
            except (KeyError, TypeError, ValueError, OverflowError):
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
            audio = message.get("audio")
            if not isinstance(audio, dict) or (
                audio.get("codec"), audio.get("sample_rate"), audio.get("channels"), audio.get("frame_ms")
            ) != (
                "pcm_s16le", RATE, 1, FRAME_MS
            ):
                await self.send_json("error", code="audio_format_unsupported", recoverable=False)
                await self.ws.close(code=1002, reason="audio format unsupported")
                return
            await self.send_json(
                "session.ready",
                protocol=1,
                supported_modes=list(self.chats),
                chat_models=list(self.chats),  # compatibility with firmware builds before brain routing
                conversation_ids={mode: self.conversation_id_for(mode) for mode in self.chats},
                shared_voice={"provider": "doubao_seeduplex", "asr": True, "tts": True},
            )
        elif kind == "mode.set":
            mode = message.get("mode")
            if not isinstance(mode, str) or mode not in self.chats:
                await self.send_json("error", code="mode_invalid", recoverable=True)
                return
            self.mode = mode
            # The device can switch brains while its microphone remains open.
            # Route the still-uncommitted utterance to the newly selected brain.
            # Once turn.end has arrived, the original routing is immutable.
            active_turn = self.turn
            if active_turn is not None and not active_turn.audio_ended and not active_turn.final_text:
                active_turn.mode = mode
                active_turn.conversation_id = self.conversation_id_for(mode)
            await self.send_json(
                "mode.updated", mode=mode, conversation_id=self.conversation_id_for(mode)
            )
        elif kind == "chat.history.clear":
            if self.turn is not None:
                await self.send_json("error", code="turn_already_active", recoverable=True)
            else:
                self.histories.clear()
                _delete_persistent_history(self.device_id)
                await self.send_json("chat.history.cleared")
        elif kind == "chat.model.set":
            model = message.get("model")
            if not isinstance(model, str) or model not in self.chats:
                await self.send_json("error", code="chat_model_unavailable", recoverable=True)
            elif self.turn is not None:
                await self.send_json("error", code="turn_already_active", recoverable=True)
            else:
                self.mode = model
                await self.send_json(
                    "mode.updated", mode=model, conversation_id=self.conversation_id_for(model)
                )
        elif kind == "turn.start":
            if self.turn is not None or self.listen_stream is not None:
                await self.send_json("error", code="turn_already_active", recoverable=True)
                return
            turn_id = message.get("turn_id", "")
            if not isinstance(turn_id, str):
                await self.send_json("error", code="turn_id_invalid", recoverable=True)
                return
            try:
                uuid.UUID(turn_id)
            except ValueError:
                await self.send_json("error", code="turn_id_invalid", recoverable=True)
                return
            input_mode = message.get("input_mode", "ptt")
            mode = message.get("mode", self.mode)
            if input_mode not in ("ptt", "long") or not isinstance(mode, str) or mode not in self.chats:
                await self.send_json("error", code="turn_options_invalid", recoverable=True)
                return
            request_id = message.get("request_id", turn_id)
            if not isinstance(request_id, str):
                await self.send_json("error", code="request_id_invalid", recoverable=True)
                return
            try:
                uuid.UUID(request_id)
            except ValueError:
                await self.send_json("error", code="request_id_invalid", recoverable=True)
                return
            turn = Turn(
                turn_id=turn_id,
                input_mode=input_mode,
                mode=mode,
                request_id=request_id,
                conversation_id=self.conversation_id_for(mode),
            )
            self.turn = turn
            turn.task = asyncio.create_task(self.run_turn(turn), name=f"turn:{turn_id}")
            await self.send_json("turn.accepted", turn_id)
        elif kind == "turn.end":
            turn = self.turn
            if turn and message.get("turn_id") == turn.turn_id and not turn.audio_ended:
                capture_limits = {
                    "capture_hold_ms": 120_000,
                    "mic_record_requests": 1_200,
                    "mic_callback_blocks": 1_200,
                    "mic_captured_samples": 2_000_000,
                    "mic_callback_span_ms": 120_000,
                    "tx_send_calls": 2_000,
                    "tx_send_total_ms": 120_000,
                    "tx_send_max_ms": 10_000,
                    "tx_queue_high_water": 32,
                    "tx_overflow_events": 100,
                }
                capture = {}
                for field_name, maximum in capture_limits.items():
                    value = message.get(field_name)
                    if type(value) is int and 0 <= value <= maximum:
                        capture[field_name] = value
                if capture:
                    LOG.info(
                        "device_capture turn=%r hold_ms=%d record_requests=%d callback_blocks=%d samples=%d callback_span_ms=%d tx_calls=%d tx_total_ms=%d tx_max_ms=%d tx_queue_high_water=%d tx_overflows=%d",
                        turn.turn_id,
                        capture.get("capture_hold_ms", 0),
                        capture.get("mic_record_requests", 0),
                        capture.get("mic_callback_blocks", 0),
                        capture.get("mic_captured_samples", 0),
                        capture.get("mic_callback_span_ms", 0),
                        capture.get("tx_send_calls", 0),
                        capture.get("tx_send_total_ms", 0),
                        capture.get("tx_send_max_ms", 0),
                        capture.get("tx_queue_high_water", 0),
                        capture.get("tx_overflow_events", 0),
                    )
                # Reserve one queue slot for the end marker even at the PCM limit.
                turn.audio_ended = True
                LOG.info(
                    "device_audio turn=%r frames=%d packets=%d pcm_ms=%d peak=%d rms_dbfs=%.1f uplink_ms=%.0f",
                    turn.turn_id, turn.audio_frame_count, turn.audio_packet_count,
                    turn.audio_frame_count * FRAME_MS, turn.audio_peak,
                    20 * math.log10(max(1.0, math.sqrt(
                        turn.audio_sum_squares / max(1, turn.audio_sample_count)
                    )) / 32768.0),
                    max(0.0, turn.audio_last_received_at - turn.audio_first_received_at) * 1000
                    if turn.audio_first_received_at else 0.0,
                )
                if turn.audio_frame_count == 0:
                    await self.send_json("turn.error", turn.turn_id, code="audio_empty", recoverable=True)
                    await self.cancel_turn("audio_empty", acknowledge=False)
                    return
                # One queue slot is reserved for this marker, so this cannot
                # fail even when the PCM queue is full.
                await turn.audio.put(None)
        elif kind == "turn.interrupt":
            turn = self.turn
            if turn and message.get("turn_id") == turn.turn_id:
                raw_reason = message.get("reason")
                allowed_reasons = {
                    "button_a_start", "button_b_stop", "long_button_start",
                    "mic_begin_failed", "mic_record_failed",
                    "uplink_queue_overflow", "downlink_protocol_error", "unspecified",
                }
                reason = raw_reason if isinstance(raw_reason, str) and raw_reason in allowed_reasons else "unclassified"
                fields = {}
                limits = {
                    "tx_send_calls": 2_000,
                    "tx_send_total_ms": 120_000,
                    "tx_send_max_ms": 10_000,
                    "tx_queue_high_water": 32,
                    "tx_overflow_events": 100,
                    "tx_sequence": 10_000,
                    "tx_frames_pending": 32,
                    "rx_queue_high_water": 32,
                    "rx_drop_events": 10_000,
                    "rx_protocol_errors": 10_000,
                }
                for name, maximum in limits.items():
                    value = message.get(name)
                    if type(value) is int and 0 <= value <= maximum:
                        fields[name] = value
                if fields:
                    LOG.info(
                        "device_interrupt turn=%r reason=%s tx_calls=%d tx_total_ms=%d tx_max_ms=%d tx_queue_high_water=%d tx_overflows=%d tx_sequence=%d tx_frames_pending=%d rx_queue_high_water=%d rx_drops=%d rx_protocol_errors=%d",
                        turn.turn_id,
                        reason,
                        fields.get("tx_send_calls", 0),
                        fields.get("tx_send_total_ms", 0),
                        fields.get("tx_send_max_ms", 0),
                        fields.get("tx_queue_high_water", 0),
                        fields.get("tx_overflow_events", 0),
                        fields.get("tx_sequence", 0),
                        fields.get("tx_frames_pending", 0),
                        fields.get("rx_queue_high_water", 0),
                        fields.get("rx_drop_events", 0),
                        fields.get("rx_protocol_errors", 0),
                    )
                await self.cancel_turn("user_interrupt")
        elif kind == "device.playback":
            status = message.get("status")
            if status not in {"speaker_started", "speaker_begin_failed", "speaker_drained"}:
                return
            fields = {}
            for name, maximum in {
                "rx_queue_high_water": 32,
                "rx_drop_events": 10_000,
                "rx_protocol_errors": 10_000,
            }.items():
                value = message.get(name)
                if type(value) is int and 0 <= value <= maximum:
                    fields[name] = value
            turn_id = message.get("turn_id", "")
            if not isinstance(turn_id, str):
                turn_id = ""
            LOG.info(
                "device_playback turn=%r status=%s rx_queue_high_water=%d rx_drops=%d rx_protocol_errors=%d",
                turn_id[:64], status,
                fields.get("rx_queue_high_water", 0),
                fields.get("rx_drop_events", 0),
                fields.get("rx_protocol_errors", 0),
            )
        elif kind == "listen.mode.set":
            mode = message.get("mode")
            if mode == "ptt":
                await self.send_json("listen.mode.updated", mode="ptt")
            elif mode == "continuous":
                stream_id = message.get("stream_id", "")
                if not isinstance(stream_id, str):
                    await self.send_json("listen.error", stream_id="", code="stream_id_invalid", recoverable=True)
                    return
                try:
                    uuid.UUID(stream_id)
                except ValueError:
                    await self.send_json("listen.error", stream_id=stream_id[:64], code="stream_id_invalid", recoverable=True)
                    return
                active_stream = self.listen_stream
                if active_stream is not None and active_stream.stream_id == stream_id:
                    # Retransmission after a lost acknowledgement is
                    # idempotent; never create a second provider session.
                    await self.send_json("listen.accepted", stream_id=stream_id, duplicate=True)
                    return
                if active_stream is not None:
                    # A new stream id means the device has already moved on.
                    # Cancel and fully reap the old listener before assigning
                    # the new one, otherwise its finally block can race and
                    # clear the replacement stream.
                    active_stream.cancelled.set()
                    if active_stream.task is not None and not active_stream.task.done():
                        active_stream.task.cancel()
                        await asyncio.gather(active_stream.task, return_exceptions=True)
                    if self.listen_stream is active_stream:
                        self.listen_stream = None
                if self.turn is not None:
                    await self.send_json("listen.error", stream_id=stream_id,
                                         code="listen_already_active", recoverable=True)
                    return
                stream = ListenStream(stream_id=stream_id)
                self.listen_stream = stream
                await self.send_json("listen.accepted", stream_id=stream_id)
                stream.task = asyncio.create_task(
                    self.run_continuous(stream), name=f"listen:{stream_id}"
                )
            else:
                await self.send_json("error", code="listen_mode_invalid", recoverable=True)
        elif kind == "listen.stop":
            stream = self.listen_stream
            if stream is not None and message.get("stream_id") == stream.stream_id and not stream.ended:
                stream.ended = True
                await stream.audio.put(None)
        else:
            await self.send_json("error", code="message_type_unknown", recoverable=True)

    async def handle_binary(self, payload: bytes) -> None:
        audio_bytes = len(payload) - HEADER
        if (
            len(payload) < HEADER + PCM_BYTES
            or payload[0] != 1
            or audio_bytes % PCM_BYTES != 0
            or audio_bytes // PCM_BYTES > MAX_INPUT_BATCH_FRAMES
        ):
            await self.send_json("error", code="audio_frame_invalid", recoverable=True)
            return
        frame_count = audio_bytes // PCM_BYTES
        stream = self.listen_stream
        if stream is not None:
            if payload[1:17] != uuid.UUID(stream.stream_id).bytes:
                await self.send_json("error", stream.stream_id, code="audio_stale_stream", recoverable=True)
                return
            if stream.ended:
                return
            seq = struct.unpack(">I", payload[17:21])[0]
            if seq != stream.sequence:
                await self.send_json("error", stream.stream_id, code="audio_sequence_invalid", recoverable=True)
                stream.ended = True
                await stream.audio.put(None)
                return
            frame_count = audio_bytes // PCM_BYTES
            stream.sequence += frame_count
            for index in range(frame_count):
                start = HEADER + index * PCM_BYTES
                await stream.audio.put(payload[start : start + PCM_BYTES])
            return
        turn = self.turn
        if turn is None:
            await self.send_json("error", code="turn_missing", recoverable=True)
            return
        if payload[1:17] != uuid.UUID(turn.turn_id).bytes:
            await self.send_json("error", turn.turn_id, code="audio_stale_turn", recoverable=True)
            return
        if turn.audio_ended:
            return
        seq = struct.unpack(">I", payload[17:21])[0]
        if seq != turn.audio_sequence:
            await self.send_json("error", turn.turn_id, code="audio_sequence_invalid", recoverable=True)
            await self.cancel_turn("audio_sequence_invalid")
            return
        turn.audio_packet_count += 1
        for index in range(frame_count):
            if turn.cancelled.is_set():
                return
            start = HEADER + index * PCM_BYTES
            frame = payload[start : start + PCM_BYTES]
            turn.audio_sequence += 1
            turn.audio_frame_count += 1
            samples = array("h")
            samples.frombytes(frame)
            if struct.pack("=H", 1) != struct.pack("<H", 1):
                samples.byteswap()
            frame_peak = max((abs(sample) for sample in samples), default=0)
            turn.audio_peak = max(turn.audio_peak, frame_peak)
            turn.audio_sum_squares += sum(sample * sample for sample in samples)
            turn.audio_sample_count += len(samples)
            received_at = time.monotonic()
            if turn.audio_first_received_at == 0.0:
                turn.audio_first_received_at = received_at
            turn.audio_last_received_at = received_at
            # Do not turn a short scheduler/network burst into a dropped call.
            # The provider uploader consumes concurrently; awaiting this
            # bounded queue propagates pressure to the WebSocket reader.
            await turn.audio.put(frame)

    async def run_turn(self, turn: Turn) -> None:
        voice = DoubaoDuplex()
        upload_task: asyncio.Task | None = None
        tts_started = False
        downsample_buffer = bytearray()
        response_text = ""
        brain_text = ""
        transcript_parts: list[str] = []
        drain_deadline = 0.0
        brain_routed = False
        provider_response_cancelled = False

        async def cancel_native_response() -> None:
            nonlocal provider_response_cancelled
            if provider_response_cancelled:
                return
            await voice.interrupt()
            await voice.wait_for_response_cancelled()
            provider_response_cancelled = True

        async def route_final_transcript() -> None:
            nonlocal brain_routed, brain_text, response_text, voice, upload_task
            if brain_routed or not turn.final_text:
                return
            if turn.input_mode != "long":
                await self.send_json("assistant.ack", turn.turn_id, text="嗯，我听着呢。")
            # Server VAD may finalize a sentence before the device's explicit
            # turn.end arrives. The uploader still owns queued PCM and must
            # send its commit/mute markers before this socket can be closed or
            # replaced for TTS; otherwise it races into socket_not_open and
            # the watch receives an empty reply.
            if upload_task is not None:
                try:
                    await asyncio.wait_for(
                        asyncio.shield(upload_task),
                        timeout=UPLOAD_DRAIN_TIMEOUT_SECONDS,
                    )
                except asyncio.TimeoutError:
                    # A final ASR event can beat the device's turn.end control
                    # frame. Stop accepting later PCM, then flush the already
                    # queued audio and explicit commit/mute markers. This
                    # bounds the wait without racing voice.close() against an
                    # active uploader.
                    LOG.warning(
                        "device_end_missing session=%s turn=%r timeout_ms=%d",
                        self.session_id, turn.turn_id,
                        int(UPLOAD_DRAIN_TIMEOUT_SECONDS * 1000),
                    )
                    turn.audio_ended = True
                    await turn.audio.put(None)
                    await upload_task
                upload_task = None
            # No more user audio is needed once ASR finalized. Close this
            # session before the backend call so it cannot expire or enqueue
            # late native-response events while the brain is working.
            await voice.close()
            command = turn.final_text.rstrip("。！？.!? ").replace(" ", "").lower()
            selection = CHAT_COMMANDS.get(command)
            if selection is not None:
                label = CHAT_LABELS[selection]
                if selection in self.chats:
                    self.mode = selection
                    await self.send_json(
                        "mode.updated", mode=selection,
                        conversation_id=self.conversation_id_for(selection),
                    )
                    brain_text = f"好，切到{label}了。"
                else:
                    brain_text = f"{label}当前未配置。"
            else:
                model = turn.mode
                if model not in self.chats:
                    raise ProviderNotConfigured("selected chat brain is unavailable")
                brain_text = await self.brain_answer(turn, model)
                if not brain_text:
                    brain_text = "我这边暂时没有拿到回复，我们再试一次好吗？"
            if turn.cancelled.is_set():
                return
            response_text = brain_text
            # Keep ASR and synthesis in separate Seeduplex sessions. The ASR
            # turn may still deliver a late canceled response.done; a fresh
            # TTS-only session prevents that stale event from ending playback.
            await voice.close()
            voice = DoubaoDuplex()
            await voice.connect()
            await voice.start(turn.mode)
            voice.phase = "tts_submission"
            await self.send_json("assistant.text.delta", turn.turn_id, text=brain_text)
            await voice.speak_text(brain_text)
            brain_routed = True

        async def send_pcm_frame(frame: bytes) -> None:
            nonlocal tts_started
            if not tts_started:
                await self.start_tts(turn)
                tts_started = True
            if turn.cancelled.is_set():
                return
            packet = _audio_header(2, turn.turn_id, turn.tts_sequence) + frame
            turn.tts_sequence += 1
            turn.tts_audio_frame_count += 1
            turn.tts_audio_byte_count += len(frame)
            async with self.send_lock:
                await self.ws.send(packet)
            await asyncio.sleep(FRAME_MS / 1000)

        async def speak_failure_notice() -> None:
            """Give an audible, truthful status if the selected brain fails."""
            nonlocal downsample_buffer, voice
            notice = "我这边暂时连不上大脑，请稍后再试。"
            await voice.close()
            voice = DoubaoDuplex()
            await voice.connect()
            await voice.start(turn.mode)
            await self.send_json("assistant.text.delta", turn.turn_id, text=notice)
            await voice.speak_text(notice)
            while not turn.cancelled.is_set():
                event = await voice.receive()
                kind = event.get("type", "")
                if kind == "response.output_audio.delta":
                    encoded = event.get("delta", "")
                    if not isinstance(encoded, str):
                        continue
                    try:
                        raw_pcm = base64.b64decode(encoded, validate=True)
                    except (ValueError, binascii.Error) as exc:
                        raise TurnProtocolError("failure_notice_audio_invalid") from exc
                    downsample_buffer.extend(_pcm24k_to_16k(raw_pcm))
                    while len(downsample_buffer) >= PCM_BYTES:
                        frame = bytes(downsample_buffer[:PCM_BYTES])
                        del downsample_buffer[:PCM_BYTES]
                        await send_pcm_frame(frame)
                elif kind == "response.done":
                    break
                elif kind == "error":
                    raise TurnProtocolError("failure_notice_provider_error")
            if downsample_buffer:
                padded = bytes(downsample_buffer) + bytes(PCM_BYTES - len(downsample_buffer))
                downsample_buffer.clear()
                await send_pcm_frame(padded)
            if tts_started:
                await self.send_json("tts.end", turn.turn_id)

        async def receive_provider_event() -> dict:
            """Propagate uplink task failures instead of waiting for provider timeout."""
            nonlocal upload_task
            if upload_task is None:
                return await voice.receive()

            receive_task = asyncio.create_task(
                voice.receive(), name=f"doubao-receive:{turn.turn_id}"
            )
            try:
                done, _ = await asyncio.wait(
                    (receive_task, upload_task),
                    return_when=asyncio.FIRST_COMPLETED,
                )
                if upload_task in done:
                    completed_upload = upload_task
                    upload_task = None
                    # Raises the original exception for the sanitized outer handler.
                    await completed_upload
                if receive_task.done():
                    return receive_task.result()
                return await receive_task
            except BaseException:
                if not receive_task.done():
                    receive_task.cancel()
                    await asyncio.gather(receive_task, return_exceptions=True)
                raise

        try:
            await voice.connect()
            await voice.start(turn.mode)
            upload_task = asyncio.create_task(self.upload_audio(turn, voice), name=f"doubao-audio:{turn.turn_id}")
            while True:
                if turn.cancelled.is_set():
                    await voice.interrupt()
                    return
                event = await receive_provider_event()
                kind = event.get("type", "")
                if kind.startswith("conversation.item.input_audio_transcription."):
                    voice.phase = "asr"
                elif kind.startswith("response.output_"):
                    voice.phase = "response_output"
                if kind == "conversation.item.input_audio_transcription.delta":
                    delta = event.get("delta", "")
                    if isinstance(delta, str) and delta:
                        transcript_parts.append(delta)
                        await self.send_json("asr.partial", turn.turn_id, text="".join(transcript_parts))
                elif kind == "conversation.item.input_audio_transcription.completed":
                    text = event.get("transcript", event.get("text", ""))
                    if isinstance(text, str) and text.strip() and not turn.final_text:
                        turn.final_text = text.strip()
                        transcript_parts = [turn.final_text]
                        await self.send_json("asr.final", turn.turn_id, text=turn.final_text)
                        await cancel_native_response()
                        await route_final_transcript()
                elif kind == "response.function_call_arguments.done":
                    # Function calling is intentionally not the brain router:
                    # native Seeduplex may ignore tool instructions and answer
                    # directly. The final ASR transcript is the route source.
                    await cancel_native_response()
                elif kind == "response.output_text.delta":
                    if not brain_routed:
                        await cancel_native_response()
                elif kind == "response.output_audio.delta":
                    if not brain_routed:
                        await cancel_native_response()
                        continue
                    encoded = event.get("delta", "")
                    if not isinstance(encoded, str):
                        continue
                    try:
                        raw_pcm = base64.b64decode(encoded, validate=True)
                    except (ValueError, binascii.Error):
                        raise TurnProtocolError("tts_audio_invalid")
                    downsample_buffer.extend(_pcm24k_to_16k(raw_pcm))
                    while len(downsample_buffer) >= PCM_BYTES:
                        frame = bytes(downsample_buffer[:PCM_BYTES])
                        del downsample_buffer[:PCM_BYTES]
                        await send_pcm_frame(frame)
                elif kind == "response.done":
                    if not brain_routed:
                        # Ignore any native answer and wait for final ASR routing.
                        continue
                    break
                elif kind == "response.output_text.done":
                    if not brain_routed:
                        await cancel_native_response()
                elif kind == "error":
                    raise TurnProtocolError("provider_error_untyped")

            if upload_task:
                await upload_task
            if turn.cancelled.is_set():
                return
            if not turn.final_text:
                await self.send_json("turn.error", turn.turn_id, code="asr_empty", recoverable=True)
                return
            if downsample_buffer:
                padded = bytes(downsample_buffer) + bytes(PCM_BYTES - len(downsample_buffer))
                await send_pcm_frame(padded)
            if not tts_started:
                LOG.warning(
                    "voice_output_missing session=%s turn=%r input_mode=%s tts_pcm_bytes=%d",
                    self.session_id, turn.turn_id, turn.input_mode, turn.tts_audio_byte_count,
                )
                await self.send_json("turn.error", turn.turn_id, code="voice_output_missing", recoverable=True)
                return
            if tts_started:
                await self.send_json("tts.end", turn.turn_id)
            if brain_routed and turn.mode in self.chats:
                self.record_exchange(turn.mode, turn.final_text, response_text or brain_text)
            await self.send_json("turn.completed", turn.turn_id, text=response_text)
        except asyncio.CancelledError:
            try:
                await voice.interrupt()
            except Exception:
                pass
            if turn.final_text and turn.mode in self.chats:
                self.record_exchange(turn.mode, turn.final_text, response_text)
            raise
        except ProviderNotConfigured:
            await self.send_json("turn.error", turn.turn_id, code="provider_unavailable", recoverable=True)
        except ProviderRequestError as exc:
            LOG.warning(
                "brain_failure session=%s turn=%r brain=%s failure_code=%s",
                self.session_id, turn.turn_id, turn.mode, exc.code,
            )
            try:
                await speak_failure_notice()
            except Exception as notice_exc:
                LOG.warning(
                    "failure_notice_failed session=%s turn=%r type=%s code=%s phase=%s",
                    self.session_id, turn.turn_id, type(notice_exc).__name__,
                    getattr(notice_exc, "code", "unavailable"),
                    getattr(notice_exc, "phase", getattr(voice, "phase", "unknown")),
                )
            if not tts_started:
                LOG.warning(
                    "failure_notice_silent session=%s turn=%r phase=%s",
                    self.session_id, turn.turn_id, getattr(voice, "phase", "unknown"),
                )
            try:
                await self.send_json(
                    "turn.error", turn.turn_id, code="brain_unavailable",
                    provider_code=exc.code, notice_audio=tts_started, recoverable=True,
                )
            except ConnectionClosed:
                pass
        except DoubaoRealtimeError as exc:
            # Keep diagnostics useful without logging audio, transcripts, API payloads, or credentials.
            now = time.monotonic()
            device_uplink_ms = (
                max(0.0, turn.audio_last_received_at - turn.audio_first_received_at) * 1000
                if turn.audio_first_received_at else 0.0
            )
            provider_audio_ms = (
                max(0.0, turn.provider_audio_last_sent_at - turn.provider_audio_first_sent_at) * 1000
                if turn.provider_audio_first_sent_at else 0.0
            )
            provider_commit_wait_ms = (
                max(0.0, now - turn.provider_commit_at) * 1000
                if turn.provider_commit_at else 0.0
            )
            LOG.warning(
                "doubao_failure session=%s turn=%r provider_code=%s provider_phase=%s provider_type=%s provider_param=%s provider_event_id=%s provider_logid=%s device_uplink_ms=%.0f provider_audio_chunks=%d provider_audio_ms=%.0f provider_commit_wait_ms=%.0f",
                self.session_id, turn.turn_id, exc.code, exc.phase,
                exc.error_type or "unavailable", exc.param or "unavailable",
                exc.event_id or "unavailable", exc.log_id or "unavailable",
                device_uplink_ms, turn.provider_audio_chunk_count,
                provider_audio_ms, provider_commit_wait_ms,
            )
            try:
                await self.send_json(
                    "turn.error", turn.turn_id, code="voice_provider_error",
                    provider_code=exc.code, provider_phase=exc.phase,
                    provider_type=exc.error_type, provider_param=exc.param,
                    provider_event_id=exc.event_id, provider_logid=exc.log_id,
                    recoverable=True,
                )
            except ConnectionClosed:
                pass
        except TurnProtocolError as exc:
            LOG.warning(
                "turn_protocol_failure session=%s turn=%r failure_code=%s",
                self.session_id, turn.turn_id, exc.code,
            )
            try:
                await self.send_json(
                    "turn.error", turn.turn_id, code="turn_failed",
                    failure_code=exc.code, recoverable=True,
                )
            except ConnectionClosed:
                pass
        except Exception as exc:
            failure_phase = getattr(voice, "phase", "unknown")
            LOG.warning(
                "provider_failure session=%s turn=%r type=%s phase=%s",
                self.session_id, turn.turn_id, type(exc).__name__, failure_phase,
            )
            try:
                await self.send_json(
                    "turn.error", turn.turn_id, code="turn_failed",
                    failure_phase=failure_phase, recoverable=True,
                )
            except ConnectionClosed:
                pass
        finally:
            if upload_task:
                if not upload_task.done():
                    upload_task.cancel()
                try:
                    await upload_task
                except (asyncio.CancelledError, Exception):
                    pass
            await voice.close()
            if self.turn is turn:
                self.turn = None

    async def run_continuous(self, stream: ListenStream) -> None:
        """Keep one Doubao session and one microphone uplink alive until listen.stop."""
        voice = DoubaoDuplex()
        upload_task: asyncio.Task | None = None
        brain_task: asyncio.Task | None = None
        brain_turn: Turn | None = None
        brain_result = ""
        brain_ready = False
        awaiting_cancel = False
        native_response_active = False
        provider_output_active = False
        output_turn_id = ""
        output_mode = ""
        output_user_text = ""
        output_text = ""
        output_seq = 0
        pcm_buffer = bytearray()
        tts_started = False
        transcript_parts: list[str] = []

        async def start_ready_speech() -> None:
            nonlocal brain_ready, provider_output_active, output_turn_id
            nonlocal output_mode, output_user_text, output_text, output_seq
            nonlocal pcm_buffer, tts_started
            if not brain_ready or awaiting_cancel or provider_output_active or brain_turn is None:
                return
            output_turn_id = brain_turn.turn_id
            output_mode = brain_turn.mode
            output_user_text = brain_turn.final_text
            output_text = brain_result or "我这边暂时没有拿到回复，我们再试一次好吗？"
            output_seq = 0
            pcm_buffer.clear()
            tts_started = False
            provider_output_active = True
            brain_ready = False
            await self.send_json("assistant.text.delta", output_turn_id, text=output_text)
            await voice.speak_text(output_text)

        async def upload_continuous_audio() -> None:
            while not stream.cancelled.is_set():
                frame = await stream.audio.get()
                if frame is None:
                    voice.phase = "audio_commit"
                    await voice.send("input_audio_buffer.commit")
                    await voice.send("input_audio_mute.commit")
                    return
                for offset in range(0, len(frame), 640):
                    if stream.cancelled.is_set():
                        return
                    chunk = frame[offset : offset + 640]
                    if len(chunk) < 640:
                        chunk += bytes(640 - len(chunk))
                    voice.phase = "audio_upload"
                    await voice.send_audio(chunk)
                    await asyncio.sleep(0.02)

        async def send_tts_pcm(raw_pcm: bytes) -> None:
            nonlocal tts_started, output_seq
            pcm_buffer.extend(_pcm24k_to_16k(raw_pcm))
            while len(pcm_buffer) >= PCM_BYTES:
                frame = bytes(pcm_buffer[:PCM_BYTES])
                del pcm_buffer[:PCM_BYTES]
                if not tts_started:
                    await self.send_json(
                        "tts.start", output_turn_id,
                        codec="pcm_s16le", sample_rate=RATE, channels=1, frame_ms=FRAME_MS,
                    )
                    tts_started = True
                packet = _audio_header(2, output_turn_id, output_seq) + frame
                output_seq += 1
                async with self.send_lock:
                    await self.ws.send(packet)
                await asyncio.sleep(FRAME_MS / 1000)

        async def harvest_brain() -> None:
            nonlocal brain_task, brain_result, brain_ready
            if brain_task is None or not brain_task.done():
                return
            try:
                brain_result = (await brain_task).strip()
                brain_ready = True
            except asyncio.CancelledError:
                brain_ready = False
            except ProviderRequestError as exc:
                LOG.warning(
                    "continuous_brain_failure session=%s brain=%s failure_code=%s",
                    self.session_id, brain_turn.mode if brain_turn else "unknown", exc.code,
                )
                if brain_turn is not None:
                    brain_result = "我这边暂时连不上大脑，请稍后再试。"
                    brain_ready = True
            except Exception as exc:
                # A workbench adapter must not tear down the always-on mic
                # session. Keep the audio route alive and turn unexpected
                # adapter failures into a short, truthful spoken fallback.
                LOG.warning(
                    "continuous_brain_failure session=%s brain=%s failure_type=%s",
                    self.session_id, brain_turn.mode if brain_turn else "unknown",
                    type(exc).__name__,
                )
                if brain_turn is not None:
                    brain_result = "我这边暂时连不上大脑，请稍后再试。"
                    brain_ready = True
            brain_task = None
            await start_ready_speech()

        try:
            await voice.connect()
            await voice.start(self.mode)
            upload_task = asyncio.create_task(
                upload_continuous_audio(), name=f"doubao-listen-uplink:{stream.stream_id}"
            )
            await self.send_json(
                "listen.ready", stream_id=stream.stream_id, mode=self.mode,
                provider="doubao_seeduplex", continuous=True,
            )
            while not stream.cancelled.is_set():
                if upload_task is not None and upload_task.done():
                    await upload_task
                    upload_task = None
                    drain_deadline = asyncio.get_running_loop().time() + 4.0
                if (stream.ended and upload_task is None and drain_deadline and
                        asyncio.get_running_loop().time() >= drain_deadline and
                        brain_task is None and not provider_output_active):
                    break
                receive_timeout = 0.5 if stream.ended and upload_task is None else None
                receive_task = asyncio.create_task(voice.receive(continuous=True))
                waiters = {receive_task}
                if brain_task is not None:
                    waiters.add(brain_task)
                if upload_task is not None:
                    waiters.add(upload_task)
                if receive_timeout is None:
                    done, _ = await asyncio.wait(waiters, return_when=asyncio.FIRST_COMPLETED)
                else:
                    done, _ = await asyncio.wait(
                        waiters, timeout=receive_timeout,
                        return_when=asyncio.FIRST_COMPLETED,
                    )
                    if not done:
                        receive_task.cancel()
                        await asyncio.gather(receive_task, return_exceptions=True)
                        continue
                if receive_task not in done:
                    receive_task.cancel()
                    await asyncio.gather(receive_task, return_exceptions=True)
                    if brain_task is not None and brain_task in done:
                        await harvest_brain()
                    if upload_task is not None and upload_task in done:
                        await upload_task
                        upload_task = None
                        drain_deadline = asyncio.get_running_loop().time() + 4.0
                    continue
                event = receive_task.result()
                kind = event.get("type", "")
                if kind == "input_audio_buffer.speech_started":
                    transcript_parts.clear()
                    if brain_task is not None and not brain_task.done():
                        brain_task.cancel()
                        await asyncio.gather(brain_task, return_exceptions=True)
                    brain_task = None
                    brain_turn = None
                    brain_ready = False
                    if provider_output_active or native_response_active:
                        cancelled_turn = output_turn_id
                        provider_output_active = False
                        native_response_active = False
                        output_turn_id = ""
                        pcm_buffer.clear()
                        tts_started = False
                        awaiting_cancel = True
                        await voice.interrupt()
                        if cancelled_turn:
                            await self.send_json("tts.cancelled", cancelled_turn, reason="user_speech")
                elif kind == "conversation.item.input_audio_transcription.delta":
                    delta = event.get("delta", "")
                    if isinstance(delta, str) and delta:
                        transcript_parts.append(delta)
                elif kind == "conversation.item.input_audio_transcription.completed":
                    transcript = event.get("transcript", event.get("text", ""))
                    if not isinstance(transcript, str) or not transcript.strip():
                        continue
                    transcript = transcript.strip()
                    mode = self.mode
                    utterance_id = str(uuid.uuid4())
                    brain_turn = Turn(
                        turn_id=utterance_id,
                        input_mode="ptt",
                        mode=mode,
                        conversation_id=self.conversation_id_for(mode),
                        final_text=transcript,
                    )
                    transcript_parts = [transcript]
                    await self.send_json("asr.final", utterance_id, text=transcript)
                    brain_result = ""
                    brain_ready = False
                    if native_response_active and not awaiting_cancel:
                        awaiting_cancel = True
                        await voice.interrupt()
                    async def generate(turn: Turn = brain_turn) -> str:
                        command = turn.final_text.rstrip("。！？.!? ").replace(" ", "").lower()
                        selection = CHAT_COMMANDS.get(command)
                        if selection is not None:
                            if selection in self.chats:
                                self.mode = selection
                                await self.send_json(
                                    "mode.updated", mode=selection,
                                    conversation_id=self.conversation_id_for(selection),
                                )
                                return f"好，切到{CHAT_LABELS[selection]}了。"
                            return f"{CHAT_LABELS[selection]}当前未配置。"
                        if turn.mode not in self.chats:
                            raise ProviderNotConfigured("selected chat brain is unavailable")
                        return await self.brain_answer(turn, turn.mode)
                    brain_task = asyncio.create_task(generate(), name=f"brain:{utterance_id}")
                elif kind == "response.canceled":
                    awaiting_cancel = False
                    native_response_active = False
                    await start_ready_speech()
                elif kind.startswith("response.output_"):
                    if not provider_output_active:
                        native_response_active = True
                        if not awaiting_cancel:
                            awaiting_cancel = True
                            await voice.interrupt()
                        continue
                    if kind == "response.output_audio.delta":
                        encoded = event.get("delta", "")
                        if isinstance(encoded, str):
                            try:
                                await send_tts_pcm(base64.b64decode(encoded, validate=True))
                            except (ValueError, binascii.Error) as exc:
                                raise TurnProtocolError("continuous_tts_audio_invalid") from exc
                    elif kind == "response.output_text.delta":
                        # Text sent to the speech buffer is already the brain's
                        # exact result; ignore provider-side duplicate text.
                        continue
                elif kind == "response.done":
                    if awaiting_cancel and not provider_output_active:
                        awaiting_cancel = False
                        native_response_active = False
                        await start_ready_speech()
                    elif provider_output_active:
                        if pcm_buffer:
                            padded = bytes(pcm_buffer) + bytes(PCM_BYTES - len(pcm_buffer))
                            pcm_buffer.clear()
                            await send_tts_pcm(padded[:PCM_BYTES])
                        if tts_started:
                            await self.send_json("tts.end", output_turn_id)
                        if output_user_text and output_mode:
                            self.record_exchange(output_mode, output_user_text, output_text)
                        await self.send_json("turn.completed", output_turn_id, text=output_text)
                        provider_output_active = False
                        native_response_active = False
                        output_turn_id = ""
                        tts_started = False
                        brain_turn = None
                    else:
                        native_response_active = False
                elif kind == "error":
                    error = event.get("error") or {}
                    code = error.get("code", "provider_error") if isinstance(error, dict) else "provider_error"
                    raise DoubaoRealtimeError(str(code), voice.log_id, "continuous_session")
                await harvest_brain()
        except asyncio.CancelledError:
            stream.cancelled.set()
            if brain_task is not None:
                brain_task.cancel()
                await asyncio.gather(brain_task, return_exceptions=True)
            raise
        except (DoubaoRealtimeError, ProviderNotConfigured, TurnProtocolError) as exc:
            LOG.warning(
                "continuous_voice_failure session=%s stream=%r type=%s code=%s phase=%s",
                self.session_id, stream.stream_id[:8], type(exc).__name__,
                getattr(exc, "code", "unavailable"), getattr(exc, "phase", voice.phase),
            )
            try:
                await self.send_json("listen.error", stream_id=stream.stream_id,
                                     code=getattr(exc, "code", "provider_unavailable"), recoverable=True)
            except ConnectionClosed:
                pass
        except Exception as exc:
            LOG.warning(
                "continuous_voice_failure session=%s stream=%r type=%s phase=%s",
                self.session_id, stream.stream_id[:8], type(exc).__name__, voice.phase,
            )
            try:
                await self.send_json("listen.error", stream_id=stream.stream_id,
                                     code="continuous_session_failed", recoverable=True)
            except ConnectionClosed:
                pass
        finally:
            if brain_task is not None and not brain_task.done():
                brain_task.cancel()
                await asyncio.gather(brain_task, return_exceptions=True)
            if upload_task is not None:
                if not upload_task.done():
                    upload_task.cancel()
                await asyncio.gather(upload_task, return_exceptions=True)
            await voice.close()
            if self.listen_stream is stream:
                self.listen_stream = None
            try:
                await self.send_json("listen.stopped", stream_id=stream.stream_id)
            except ConnectionClosed:
                pass

    async def upload_audio(self, turn: Turn, voice: DoubaoDuplex) -> None:
        while not turn.cancelled.is_set():
            frame = await turn.audio.get()
            if frame is None:
                voice.phase = "audio_commit"
                turn.provider_commit_at = time.monotonic()
                await voice.send("input_audio_buffer.commit")
                # PTT stops microphone capture at key release. Seeduplex still
                # requires an explicit mute commit when the client stops
                # sending audio; otherwise the uplink keepalive expires before
                # final ASR / tool-call events can be delivered.
                await voice.send("input_audio_mute.commit")
                voice.phase = "await_model"
                return
            for offset in range(0, len(frame), 640):
                if turn.cancelled.is_set():
                    return
                chunk = frame[offset:offset + 640]
                if len(chunk) < 640:
                    chunk += bytes(640 - len(chunk))
                sent_at = time.monotonic()
                voice.phase = "audio_upload"
                if turn.provider_audio_first_sent_at == 0.0:
                    turn.provider_audio_first_sent_at = sent_at
                turn.provider_audio_last_sent_at = sent_at
                await voice.send_audio(chunk)
                turn.provider_audio_chunk_count += 1
                await asyncio.sleep(0.02)

    async def brain_answer(self, turn: Turn, model: str) -> str:
        history_key = (model, turn.mode)
        history = self.histories.get(history_key, []) + [{"role": "user", "content": turn.final_text}]
        parts: list[str] = []
        try:
            async for fragment in self.chats[model].stream(history, turn.mode, turn.input_mode):
                if turn.cancelled.is_set():
                    return "".join(parts).strip()
                parts.append(fragment)
        except asyncio.CancelledError:
            raise
        return "".join(parts).strip()

    def record_exchange(self, model: str, user_text: str, assistant_text: str) -> None:
        if not user_text:
            return
        history_key = (model, model)
        history = self.histories.get(history_key, []) + [{"role": "user", "content": user_text}]
        if assistant_text:
            history.append({"role": "assistant", "content": assistant_text[-12000:]})
        self.histories[history_key] = history[-40:]

    async def start_tts(self, turn: Turn) -> None:
        await self.send_json("tts.start", turn.turn_id, codec="pcm_s16le", sample_rate=RATE, channels=1, frame_ms=FRAME_MS)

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
            stream = self.listen_stream
            if stream is not None:
                stream.cancelled.set()
                if stream.task is not None and not stream.task.done():
                    stream.task.cancel()
                    await asyncio.gather(stream.task, return_exceptions=True)
                if self.listen_stream is stream:
                    self.listen_stream = None
            if self.turn is not None:
                await self.cancel_turn("device_disconnected", acknowledge=False)


async def handler(ws: ServerConnection) -> None:
    if ws.request.path != "/c152/v1/stream":
        await ws.close(code=1008, reason="unknown route")
        return
    # Device identity is in session.start, so defer auth but enforce a short deadline.
    registered_device = None
    session = None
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
            histories = history_for_device(device_id)
            ACTIVE_DEVICES.add(device_id)
            registered_device = device_id
        if not DOUBAO_CONFIGURED:
            await ws.close(code=1011, reason="voice providers unavailable")
            return
        chats = {}
        if os.getenv("HERMES_BASE_URL") and os.getenv("HERMES_API_KEY"):
            chats["hermes"] = OpenAIChat("HERMES")
        if all(os.getenv(f"HUNYUAN_{setting}") for setting in ("BASE_URL", "API_KEY", "MODEL")):
            chats["companion"] = OpenAIChat("HUNYUAN")
        if os.getenv("FEIYU_GATEWAY_URL"):
            chats["feiyu"] = FeiyuGatewayChat()
        else:
            try:
                chats["feiyu"] = DSHHeadlessChat()
            except ProviderNotConfigured:
                pass
        session = BridgeSession(ws, device_id, chats, histories)
        await session.handle_text(first)
        await session.run()
    except (asyncio.TimeoutError, json.JSONDecodeError, ProviderNotConfigured, KeyError, ValueError) as exc:
        LOG.warning("session rejected reason=%s", type(exc).__name__)
        await ws.close(code=1008, reason="session setup failed")
    finally:
        if registered_device is not None:
            async with ACTIVE_DEVICES_LOCK:
                ACTIVE_DEVICES.discard(registered_device)
                if session is not None:
                    if session.histories:
                        DEVICE_HISTORY[registered_device] = (
                            time.monotonic() + HISTORY_TTL_SECONDS, session.histories
                        )
                        _save_persistent_history(registered_device, session.histories)
                    else:
                        DEVICE_HISTORY.pop(registered_device, None)
                        _delete_persistent_history(registered_device)


def process_request(connection: ServerConnection, request: Request) -> Response | None:
    if request.path != "/healthz":
        return None
    # Liveness only: provider/backend readiness is confirmed by authenticated
    # session.ready and its supported_modes, never by this public endpoint.
    return Response(
        200,
        "OK",
        Headers([("Content-Type", "application/json"), ("Cache-Control", "no-store")]),
        b'{"status":"ok","service":"c152-bridge","scope":"process"}',
    )


async def main() -> None:
    logging.basicConfig(level=os.environ.get("LOG_LEVEL", "INFO"), format="%(asctime)s %(levelname)s %(name)s %(message)s")
    host = os.environ.get("C152_BIND_HOST", "127.0.0.1")
    port = int(os.environ.get("C152_BIND_PORT", "8765"))
    if host not in ("127.0.0.1", "::1", "localhost"):
        raise RuntimeError("Bridge must bind to loopback; use the existing HTTPS reverse proxy")
    if not TOKENS:
        raise RuntimeError("C152_DEVICE_TOKENS_JSON must contain at least one per-device token")
    has_hermes = bool(os.environ.get("HERMES_BASE_URL") and os.environ.get("HERMES_API_KEY"))
    has_companion = all(
        os.environ.get(f"HUNYUAN_{setting}") for setting in ("BASE_URL", "API_KEY", "MODEL")
    )
    feiyu_command = os.environ.get("FEIYU_HEADLESS_COMMAND", "/opt/data/scripts/dsh_bridge.sh")
    has_feiyu = bool(os.environ.get("FEIYU_GATEWAY_URL")) or (
        os.path.isfile(feiyu_command)
        and (feiyu_command.lower().endswith(".sh") or os.access(feiyu_command, os.X_OK))
    )
    if not (has_hermes or has_companion or has_feiyu):
        raise RuntimeError("Configure at least one chat destination: Hermes, companion, or Feiyu DSH")
    # Reject startup without the shared Doubao speech credential.
    global DOUBAO_CONFIGURED
    DOUBAO_CONFIGURED = bool(os.environ.get("DOUBAO_API_KEY"))
    if not DOUBAO_CONFIGURED:
        raise ProviderNotConfigured("DOUBAO_API_KEY is required")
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
