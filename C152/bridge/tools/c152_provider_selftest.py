#!/usr/bin/env python3
"""Explicit low-volume live API check. Emits metrics only, never reply text or secrets."""
from __future__ import annotations

import asyncio
import argparse
import base64
import json
import time

from c152_bridge.doubao_voice import DoubaoDuplex
from c152_bridge.providers import FeiyuGatewayChat, OpenAIChat
from c152_bridge.app import _pcm24k_to_16k

PROMPT = "C152自动连通测试：只回复‘接口正常’，不要调用工具，不要执行任何操作。"
ASR_PHRASE = "语音链路自动测试"


def safe_error(exc: Exception) -> str:
    code = getattr(exc, "code", None)
    if isinstance(code, str):
        return code[:64]
    return type(exc).__name__


async def check_chat(name: str, client, mode: str) -> dict:
    started = time.monotonic()
    reply_chars = 0
    try:
        async for part in client.stream([{"role": "user", "content": PROMPT}], mode=mode):
            reply_chars += len(part)
            if reply_chars > 4096:
                return {"endpoint": name, "status": "fail", "reason": "reply_too_long",
                        "elapsed_ms": round((time.monotonic() - started) * 1000)}
        return {"endpoint": name, "status": "pass" if reply_chars else "fail",
                "reply_chars": reply_chars, "elapsed_ms": round((time.monotonic() - started) * 1000)}
    except Exception as exc:
        return {"endpoint": name, "status": "fail", "reason": safe_error(exc),
                "elapsed_ms": round((time.monotonic() - started) * 1000)}


async def check_doubao_tts_asr() -> dict:
    started = time.monotonic()
    output = bytearray()
    events_seen: set[str] = set()
    tts = DoubaoDuplex()
    try:
        await tts.connect()
        await tts.start("companion")
        await tts.speak_text(ASR_PHRASE)
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            event = await tts.receive()
            kind = event.get("type", "")
            events_seen.add(kind)
            if kind == "response.output_audio.delta":
                encoded = event.get("delta", "")
                if isinstance(encoded, str):
                    output.extend(base64.b64decode(encoded, validate=True))
            if kind == "response.done":
                break
        if not output:
            return {"endpoint": "doubao_tts", "status": "fail", "reason": "no_audio",
                    "events": sorted(events_seen), "elapsed_ms": round((time.monotonic() - started) * 1000)}
    except Exception as exc:
        return {"endpoint": "doubao_tts", "status": "fail", "reason": safe_error(exc),
                "elapsed_ms": round((time.monotonic() - started) * 1000)}
    finally:
        try:
            await asyncio.wait_for(tts.close(), timeout=3)
        except Exception:
            pass

    # Feed the synthetic TTS PCM back through the official 16 kHz audio input
    # protocol. Audio remains in memory; no recording or transcript is written.
    input_pcm = _pcm24k_to_16k(bytes(output))
    asr = DoubaoDuplex()
    transcript_chars = 0
    transcript_match = False
    asr_events: set[str] = set()
    try:
        await asr.connect()
        await asr.start("companion")
        frame_bytes = 640  # 20 ms, 16 kHz, mono PCM16
        for offset in range(0, len(input_pcm), frame_bytes):
            frame = input_pcm[offset:offset + frame_bytes]
            if len(frame) < frame_bytes:
                frame += bytes(frame_bytes - len(frame))
            await asr.send_audio(frame)
            await asyncio.sleep(0.02)
        await asr.send("input_audio_buffer.commit")
        await asr.send("input_audio_mute.commit")
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            event = await asr.receive()
            kind = event.get("type", "")
            asr_events.add(kind)
            if kind == "conversation.item.input_audio_transcription.completed":
                transcript = event.get("transcript", event.get("text", ""))
                if isinstance(transcript, str):
                    transcript_chars = len(transcript)
                    transcript_match = ASR_PHRASE in transcript.replace(" ", "")
                break
        return {
            "endpoint": "doubao_tts_asr_synthetic",
            "status": "pass" if transcript_match else "fail",
            "tts_audio_bytes": len(output), "asr_input_bytes": len(input_pcm),
            "transcript_chars": transcript_chars, "test_phrase_match": transcript_match,
            "asr_events": sorted(asr_events), "elapsed_ms": round((time.monotonic() - started) * 1000),
            "audio_saved": False, "transcript_saved": False,
        }
    except Exception as exc:
        return {"endpoint": "doubao_tts_asr_synthetic", "status": "fail",
                "reason": safe_error(exc), "tts_audio_bytes": len(output),
                "elapsed_ms": round((time.monotonic() - started) * 1000),
                "audio_saved": False, "transcript_saved": False}
    finally:
        try:
            await asyncio.wait_for(asr.close(), timeout=3)
        except Exception:
            pass


async def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--voice-only", action="store_true", help="只跑豆包合成与合成音频识别")
    args = parser.parse_args()
    results = []
    if not args.voice_only:
        results.append(await check_chat("companion_hunyuan", OpenAIChat("HUNYUAN"), "companion"))
        results.append(await check_chat("hermes", OpenAIChat("HERMES"), "hermes"))
        try:
            results.append(await check_chat("feiyu_dsh", FeiyuGatewayChat(), "feiyu"))
        except Exception as exc:
            results.append({"endpoint": "feiyu_dsh", "status": "fail", "reason": safe_error(exc)})
    results.append(await check_doubao_tts_asr())
    print(json.dumps({"results": results, "reply_text_saved": False}, ensure_ascii=False))


if __name__ == "__main__":
    asyncio.run(main())
