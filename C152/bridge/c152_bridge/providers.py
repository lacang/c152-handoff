"""Provider contracts and the existing Hermes OpenAI-compatible adapter."""

from __future__ import annotations

import asyncio
import importlib
import json
import os
from dataclasses import dataclass
from typing import AsyncIterator, Protocol

import aiohttp


@dataclass(frozen=True)
class ASREvent:
    kind: str  # partial or final
    text: str


class ASRProvider(Protocol):
    async def transcribe(self, pcm_frames: AsyncIterator[bytes]) -> AsyncIterator[ASREvent]: ...


class TTSProvider(Protocol):
    async def synthesize(self, text: str) -> AsyncIterator[bytes]: ...


class ProviderNotConfigured(RuntimeError):
    pass


def load_factory(spec: str, name: str):
    if not spec:
        raise ProviderNotConfigured(f"{name} adapter is not configured")
    module_name, separator, attribute = spec.partition(":")
    if not separator:
        raise ValueError(f"{name} adapter must be module:factory")
    module = importlib.import_module(module_name)
    factory = getattr(module, attribute)
    return factory()


class HermesChat:
    """Cancelable SSE client for the existing Hermes chat-completions endpoint."""

    def __init__(self) -> None:
        self.base_url = os.environ["HERMES_BASE_URL"].rstrip("/")
        self.api_key = os.environ["HERMES_API_KEY"]
        self.model = os.environ.get("HERMES_MODEL", "hermes-agent")
        self.timeout = aiohttp.ClientTimeout(
            total=float(os.environ.get("HERMES_TIMEOUT_SECONDS", "180")),
            connect=10,
            sock_read=60,
        )

    async def stream(self, history: list[dict[str, str]], mode: str) -> AsyncIterator[str]:
        if not self.api_key:
            raise ProviderNotConfigured("Hermes API key is missing")
        system = (
            "你是 C152 设备上的 Hermes 助手。简短、自然地回复中文。"
            "设备模式仅作交互路由提示，不得声称未执行的外部工作已经完成。"
        )
        if mode == "companion":
            system += "当前为陪伴聊天；不要创建工程任务或声称正在后台执行。"
        elif mode == "work":
            system += "当前为工作模式；若需要耗时工具，应先说明尚未开始，除非已有真实任务回执。"
        payload = {
            "model": self.model,
            "stream": True,
            "max_tokens": 512,
            "messages": [{"role": "system", "content": system}, *history[-16:]],
        }
        headers = {"Authorization": f"Bearer {self.api_key}", "Accept": "text/event-stream"}
        async with aiohttp.ClientSession(timeout=self.timeout) as session:
            async with session.post(
                f"{self.base_url}/chat/completions", json=payload, headers=headers
            ) as response:
                if response.status >= 400:
                    raise RuntimeError(f"Hermes HTTP {response.status}")
                if response.content_type != "text/event-stream":
                    # Preserve functionality if this endpoint ignores stream=true;
                    # this fallback is buffered and therefore has higher latency.
                    body = await response.json(content_type=None)
                    try:
                        content = body["choices"][0]["message"]["content"]
                    except (KeyError, IndexError, TypeError) as exc:
                        raise RuntimeError("Hermes response is neither SSE nor chat-completions JSON") from exc
                    if isinstance(content, str) and content:
                        yield content
                    return
                while True:
                    raw = await response.content.readline()
                    if not raw:
                        return
                    line = raw.decode("utf-8", "replace").strip()
                    if not line.startswith("data:"):
                        continue
                    data = line[5:].strip()
                    if data == "[DONE]":
                        return
                    try:
                        event = json.loads(data)
                        fragment = event["choices"][0].get("delta", {}).get("content")
                    except (ValueError, KeyError, IndexError, TypeError):
                        continue
                    if isinstance(fragment, str) and fragment:
                        yield fragment


def create_asr() -> ASRProvider:
    return load_factory(os.environ.get("C152_ASR_ADAPTER", ""), "ASR")


def create_tts() -> TTSProvider:
    return load_factory(os.environ.get("C152_TTS_ADAPTER", ""), "TTS")
