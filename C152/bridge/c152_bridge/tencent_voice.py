"""Tencent Cloud realtime ASR and streaming TTS adapters.

Credentials stay in the Bridge process environment. This module opens paid API
sessions only when a device turn actually uses speech; importing it is free.
"""

from __future__ import annotations

import asyncio
import base64
import hashlib
import hmac
import json
import os
import secrets
import time
import uuid
from typing import AsyncIterator
from urllib.parse import quote, urlencode

from websockets.asyncio.client import connect
from websockets.exceptions import ConnectionClosed

from .providers import ASREvent, ProviderNotConfigured

ASR_HOST = "asr.cloud.tencent.com"
ASR_PATH_PREFIX = "/asr/v2"
TTS_HOST = "tts.cloud.tencent.com"
TTS_PATH = "/stream_wsv2"
FRAME_BYTES = 1280
ASR_PACKET_BYTES = 6400  # Tencent recommends 200 ms PCM packets at real-time speed.


def _required(name: str) -> str:
    value = os.environ.get(name, "")
    if not value:
        raise ProviderNotConfigured(f"missing Tencent setting {name}")
    return value


def _hmac_sha1_b64(secret: str, message: str) -> str:
    digest = hmac.new(secret.encode(), message.encode(), hashlib.sha1).digest()
    return base64.b64encode(digest).decode("ascii")


def _asr_url(voice_id: str) -> str:
    app_id = _required("TENCENT_VOICE_APP_ID")
    secret_id = _required("TENCENT_VOICE_SECRET_ID")
    secret_key = _required("TENCENT_VOICE_SECRET_KEY")
    timestamp = int(time.time())
    params = {
        "engine_model_type": os.environ.get("TENCENT_ASR_ENGINE", "16k_zh"),
        "expired": timestamp + 3600,
        "needvad": 1,
        "max_speak_time": 90000,
        "nonce": secrets.randbelow(9_000_000_000) + 1,
        "secretid": secret_id,
        "timestamp": timestamp,
        "voice_format": 1,
        "voice_id": voice_id,
    }
    query = "&".join(f"{key}={params[key]}" for key in sorted(params))
    signed_text = f"{ASR_HOST}{ASR_PATH_PREFIX}/{app_id}?{query}"
    signature = quote(_hmac_sha1_b64(secret_key, signed_text), safe="")
    return f"wss://{signed_text}&signature={signature}"


def _tts_url(session_id: str) -> str:
    app_id = int(_required("TENCENT_VOICE_APP_ID"))
    secret_id = _required("TENCENT_VOICE_SECRET_ID")
    secret_key = _required("TENCENT_VOICE_SECRET_KEY")
    timestamp = int(time.time())
    params = {
        "Action": "TextToStreamAudioWSv2",
        "AppId": app_id,
        "Codec": "pcm",
        "Expired": timestamp + 3600,
        "SampleRate": 16000,
        "SecretId": secret_id,
        "SessionId": session_id,
        "Speed": float(os.environ.get("TENCENT_TTS_SPEED", "0")),
        "Timestamp": timestamp,
        "VoiceType": int(_required("TENCENT_TTS_VOICE_TYPE")),
        "Volume": int(os.environ.get("TENCENT_TTS_VOLUME", "0")),
    }
    canonical_params = "&".join(f"{key}={params[key]}" for key in sorted(params))
    signed_text = f"GET{TTS_HOST}{TTS_PATH}?{canonical_params}"
    params["Signature"] = _hmac_sha1_b64(secret_key, signed_text)
    return f"wss://{TTS_HOST}{TTS_PATH}?{urlencode(params)}"


class TencentASR:
    async def transcribe(self, pcm_frames: AsyncIterator[bytes]) -> AsyncIterator[ASREvent]:
        voice_id = str(uuid.uuid4())
        ws = await connect(_asr_url(voice_id), open_timeout=10, close_timeout=2, max_size=2**20)
        sender: asyncio.Task | None = None
        receiver: asyncio.Task | None = None
        events: asyncio.Queue[ASREvent | BaseException | None] = asyncio.Queue(maxsize=32)
        segments: dict[int, str] = {}

        async def send_audio() -> None:
            pending = bytearray()
            async for frame in pcm_frames:
                if len(frame) != FRAME_BYTES:
                    raise ValueError("C152 uplink frame must be 1280 bytes")
                pending.extend(frame)
                while len(pending) >= ASR_PACKET_BYTES:
                    await ws.send(bytes(pending[:ASR_PACKET_BYTES]))
                    del pending[:ASR_PACKET_BYTES]
            if pending:
                # Final packet may be shorter than 200 ms; it still contains whole PCM samples.
                if len(pending) % 2:
                    pending.pop()
                if pending:
                    await ws.send(bytes(pending))
            await ws.send(json.dumps({"type": "end"}, separators=(",", ":")))

        async def receive_results() -> None:
            while True:
                raw = await asyncio.wait_for(ws.recv(), timeout=120)
                if not isinstance(raw, str):
                    continue
                message = json.loads(raw)
                code = int(message.get("code", 0))
                if code != 0:
                    raise RuntimeError(f"Tencent ASR error code={code}")
                result = message.get("result") or {}
                if "voice_text_str" in result:
                    index = int(result.get("index", 0))
                    segments[index] = str(result.get("voice_text_str", ""))
                    current = "".join(segments[key] for key in sorted(segments))
                    if int(result.get("slice_type", 0)) in (1, 2) and current:
                        await events.put(ASREvent("partial", current))
                if int(message.get("final", 0)) == 1:
                    final_text = "".join(segments[key] for key in sorted(segments)).strip()
                    await events.put(ASREvent("final", final_text))
                    await events.put(None)
                    return

        async def supervised(coro) -> None:
            try:
                await coro
            except asyncio.CancelledError:
                raise
            except Exception as exc:
                await events.put(exc)

        try:
            # Tencent confirms the signed handshake before accepting audio.
            greeting = json.loads(await asyncio.wait_for(ws.recv(), timeout=10))
            if int(greeting.get("code", -1)) != 0:
                raise RuntimeError(f"Tencent ASR handshake error code={greeting.get('code')}")
            sender = asyncio.create_task(supervised(send_audio()), name=f"asr-send:{voice_id}")
            receiver = asyncio.create_task(supervised(receive_results()), name=f"asr-recv:{voice_id}")
            while True:
                item = await events.get()
                if item is None:
                    break
                if isinstance(item, BaseException):
                    raise item
                yield item
            await sender
            await receiver
        except asyncio.CancelledError:
            raise
        except Exception:
            raise
        finally:
            cancelled = []
            for task in (sender, receiver):
                if task and not task.done():
                    task.cancel()
                    cancelled.append(task)
            if cancelled:
                await asyncio.gather(*cancelled, return_exceptions=True)
            await ws.close()


class TencentTTS:
    async def synthesize(self, text: str) -> AsyncIterator[bytes]:
        session_id = str(uuid.uuid4())
        ws = await connect(_tts_url(session_id), open_timeout=10, close_timeout=2, max_size=2**20)
        try:
            while True:
                ready = await asyncio.wait_for(ws.recv(), timeout=15)
                if not isinstance(ready, str):
                    continue
                event = json.loads(ready)
                if int(event.get("code", 0)) != 0:
                    raise RuntimeError(f"Tencent TTS handshake error code={event.get('code')}")
                if int(event.get("ready", 0)) == 1:
                    break
            clean_text = text.strip()
            if not clean_text:
                return
            if clean_text[-1] not in "。！？.!?；;\n":
                clean_text += "。"
            await ws.send(json.dumps({
                "session_id": session_id,
                "message_id": str(uuid.uuid4()),
                "action": "ACTION_SYNTHESIS",
                "data": clean_text,
            }, ensure_ascii=False, separators=(",", ":")))
            await ws.send(json.dumps({
                "session_id": session_id,
                "message_id": str(uuid.uuid4()),
                "action": "ACTION_COMPLETE",
                "data": "",
            }, separators=(",", ":")))
            while True:
                response = await asyncio.wait_for(ws.recv(), timeout=60)
                if isinstance(response, bytes):
                    yield response
                    continue
                event = json.loads(response)
                if int(event.get("code", 0)) != 0:
                    raise RuntimeError(f"Tencent TTS error code={event.get('code')}")
                if int(event.get("final", 0)) == 1:
                    return
        except ConnectionClosed as exc:
            raise RuntimeError("Tencent TTS connection closed before final") from exc
        finally:
            await ws.close()


def create_asr() -> TencentASR:
    # Fail at startup if the secret set isn't complete; no credentials in firmware.
    for name in ("TENCENT_VOICE_APP_ID", "TENCENT_VOICE_SECRET_ID", "TENCENT_VOICE_SECRET_KEY"):
        _required(name)
    return TencentASR()


def create_tts() -> TencentTTS:
    _required("TENCENT_TTS_VOICE_TYPE")
    return TencentTTS()
