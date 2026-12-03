"""Chat adapters for the three selectable conversation brains."""

from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path

import aiohttp


class ProviderNotConfigured(RuntimeError):
    pass


class ProviderRequestError(RuntimeError):
    """A fixed, content-free provider failure code safe for logs and devices."""

    def __init__(self, code: str) -> None:
        self.code = code
        super().__init__(code)


_FEIYU_GATEWAY_ERROR_CODES = {
    "timeout": "feiyu_timeout",
    "auth": "feiyu_auth",
    "quota": "feiyu_quota",
    "headless_exit": "feiyu_headless_exit",
    "empty_answer": "feiyu_empty_answer",
    "session_error": "feiyu_session_error",
    "task_error": "feiyu_task_error",
}


def _feiyu_failure_code(detail: str, structured_code: str = "") -> str:
    # Prefer a bounded machine-readable code when a gateway supports it. Never
    # forward arbitrary upstream error text to logs or the watch.
    normalized_code = structured_code.strip().lower()
    if normalized_code in _FEIYU_GATEWAY_ERROR_CODES:
        return _FEIYU_GATEWAY_ERROR_CODES[normalized_code]
    value = detail.lower()
    if "timeout" in value or "timed out" in value or "超时" in value:
        return "feiyu_timeout"
    if any(term in value for term in ("unauthorized", "forbidden", "401", "403", "api key", "credential", "鉴权", "密钥")):
        return "feiyu_auth"
    if any(term in value for term in ("429", "rate limit", "quota", "billing", "额度", "限流", "余额")):
        return "feiyu_quota"
    if "exit code" in value or "退出码" in value:
        return "feiyu_headless_exit"
    if "no answer" in value or "无回复" in value or "returned no answer" in value:
        return "feiyu_empty_answer"
    if "session" in value or "会话" in value:
        return "feiyu_session_error"
    return "feiyu_task_error"


class OpenAIChat:
    """Cancelable SSE client for an OpenAI-compatible chat-completions endpoint."""

    def __init__(self, prefix: str = "HERMES") -> None:
        self.base_url = os.environ[f"{prefix}_BASE_URL"].rstrip("/")
        self.api_key = os.environ[f"{prefix}_API_KEY"]
        self.model = os.environ.get(f"{prefix}_MODEL", "hermes-agent")
        self.timeout = aiohttp.ClientTimeout(
            total=float(os.environ.get(f"{prefix}_TIMEOUT_SECONDS", "180")),
            connect=10,
            sock_read=60,
        )

    async def stream(
        self, history: list[dict[str, str]], mode: str, input_mode: str = "ptt"
    ) -> AsyncIterator[str]:
        if not self.api_key:
            raise ProviderNotConfigured("Chat API key is missing")
        system = (
            "你是 C152 设备上的助手。简短、自然地回复中文。"
            "设备模式仅作交互路由提示，不得声称未执行的外部工作已经完成。"
            "如果上一条助手回复被用户打断，请承接对话中已经说出的部分继续，不要从头重复。"
            "用户说话时不要抢话；等本轮语音结束后再回答。"
        )
        if input_mode == "long":
            system += "用户刚完成长语音输入，直接回应内容，不要用机械的‘嗯我听着’开场。"
        else:
            system += "回答时可先用简短自然的话承接用户，例如‘嗯’或‘好’，不要每轮机械重复，也不要在用户说话时插话。"
        if mode == "companion":
            system += (
                "当前为日常陪伴模式。你只负责聊天、关系上下文和陪伴；不要替用户分配、创建或声称已提交工作任务。"
                "如果用户要求执行工作，坦率说明当前在陪伴模式，并建议用户明确切换到大肥鱼或 Hermes 工作台；"
                "不得暗示已经转交、后台运行或取得任务进度。"
            )
        elif mode == "hermes":
            system += (
                "当前为 Hermes 工作台，直接处理用户交给本工作台的请求。"
                "只有实际工具回执才能证明外部操作或后台任务已经执行；没有回执时明确说明尚未执行。"
            )
        elif mode == "work":
            system += "当前为工作模式；若需要耗时工具，应先说明尚未开始，除非已有真实任务回执。"
        payload = {
            "model": self.model,
            "stream": True,
            "max_tokens": 512,
            "messages": [{"role": "system", "content": system}, *history[-40:]],
        }
        if self.base_url.startswith("https://tokenhub.tencentmaas.com"):
            payload["thinking"] = {"type": "disabled"}
        headers = {"Authorization": f"Bearer {self.api_key}", "Accept": "text/event-stream"}
        try:
            async with aiohttp.ClientSession(timeout=self.timeout) as session:
                async with session.post(
                    f"{self.base_url}/chat/completions", json=payload,
                    headers=headers, allow_redirects=False,
                ) as response:
                    if response.status != 200:
                        # Never include upstream body text: providers may echo
                        # prompts, account details, or credential diagnostics.
                        raise ProviderRequestError(f"chat_http_{response.status}")
                    if response.content_type != "text/event-stream":
                        # Preserve functionality if this endpoint ignores
                        # stream=true; this fallback is buffered and slower.
                        try:
                            body = await response.json(content_type=None)
                            content = body["choices"][0]["message"]["content"]
                        except (aiohttp.ClientError, asyncio.TimeoutError):
                            raise
                        except (ValueError, KeyError, IndexError, TypeError) as exc:
                            raise ProviderRequestError("chat_invalid_response") from exc
                        if isinstance(content, str) and content:
                            yield content
                        else:
                            raise ProviderRequestError("chat_empty_response")
                        return
                    received_content = False
                    while True:
                        raw = await response.content.readline()
                        if not raw:
                            if not received_content:
                                raise ProviderRequestError("chat_empty_response")
                            return
                        line = raw.decode("utf-8", "replace").strip()
                        if not line.startswith("data:"):
                            continue
                        data = line[5:].strip()
                        if data == "[DONE]":
                            if not received_content:
                                raise ProviderRequestError("chat_empty_response")
                            return
                        try:
                            event = json.loads(data)
                        except ValueError:
                            raise ProviderRequestError("chat_invalid_event")
                        if isinstance(event, dict) and event.get("error"):
                            raise ProviderRequestError("chat_upstream_error")
                        try:
                            fragment = event["choices"][0].get("delta", {}).get("content")
                        except (KeyError, IndexError, TypeError):
                            # Ignore metadata-only SSE events, but don't hide
                            # explicit provider errors or malformed JSON above.
                            continue
                        if isinstance(fragment, str) and fragment:
                            received_content = True
                            yield fragment
        except ProviderRequestError:
            raise
        except asyncio.TimeoutError as exc:
            raise ProviderRequestError("chat_timeout") from exc
        except aiohttp.ClientError as exc:
            raise ProviderRequestError("chat_transport_error") from exc


class DSHHeadlessChat:
    """Run the existing Feiyu/DSH headless workbench without copying credentials.

    The private server launcher reads the Hunyuan key from its protected file,
    injects it into the child process environment, and execs DSH. C152 sends
    only the bounded conversation context to that one-shot task.
    """

    def __init__(self) -> None:
        self.command = os.environ.get(
            "FEIYU_HEADLESS_COMMAND", "/opt/data/scripts/dsh_bridge.sh"
        )
        if not Path(self.command).is_file():
            raise ProviderNotConfigured("Feiyu DSH headless launcher is unavailable")
        self.script_mode = Path(self.command).suffix.lower() == ".sh"
        self.timeout = float(os.environ.get("FEIYU_HEADLESS_TIMEOUT_SECONDS", "120"))

    @staticmethod
    def _prompt(history: list[dict[str, str]], mode: str, input_mode: str) -> str:
        bounded: list[dict[str, str]] = []
        remaining = 18_000
        for message in reversed(history[-24:]):
            content = str(message.get("content", ""))[-3_000:]
            if not content or remaining <= 0:
                continue
            content = content[-remaining:]
            bounded.append({
                "role": "assistant" if message.get("role") == "assistant" else "user",
                "content": content,
            })
            remaining -= len(content)
        bounded.reverse()
        transcript = json.dumps(bounded, ensure_ascii=False, separators=(",", ":"))
        acknowledgment = (
            "用户说完后可先用简短自然的话承接，不要每轮机械重复。"
            if input_mode != "long"
            else "用户刚完成长语音输入，直接回应内容，不要用机械的听话确认开场。"
        )
        return (
            "你是 C152 的大肥鱼工作台，用户已明确选择直接与你对话。"
            "用简体中文自然回答，回答用户最后一条消息；需要执行工作时使用当前工作台可用工具。"
            "不要输出思考过程，不要声称没有工具回执的工作已完成。"
            "如果用户打断了上一条回答，请承接已说出的内容，不要从头重复。\n"
            f"{acknowledgment}\n"
            f"当前对话路由：{mode}。以下是有序对话记录 JSON：\n{transcript}"
        )

    async def stream(
        self, history: list[dict[str, str]], mode: str, input_mode: str = "ptt"
    ) -> AsyncIterator[str]:
        prompt = self._prompt(history, mode, input_mode)
        command = (
            ["bash", self.command, prompt]
            if self.script_mode
            else [self.command, "--json", "-"]
        )
        try:
            process = await asyncio.create_subprocess_exec(
                *command,
                stdin=asyncio.subprocess.PIPE,
                stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.DEVNULL,
            )
        except OSError as exc:
            raise ProviderRequestError("feiyu_launcher_unavailable") from exc
        streamed = False
        final_text = ""
        try:
            assert process.stdin is not None and process.stdout is not None
            if not self.script_mode:
                process.stdin.write(prompt.encode("utf-8"))
                await process.stdin.drain()
            process.stdin.close()
            async with asyncio.timeout(self.timeout):
                async for raw in process.stdout:
                    if len(raw) > 256 * 1024:
                        raise ProviderRequestError("feiyu_event_too_large")
                    if self.script_mode:
                        final_text += raw.decode("utf-8", "replace")
                        continue
                    try:
                        event = json.loads(raw)
                    except (json.JSONDecodeError, UnicodeDecodeError):
                        continue
                    kind = event.get("type")
                    text = event.get("text")
                    if kind == "text" and isinstance(text, str) and text:
                        streamed = True
                        yield text
                    elif kind == "final" and isinstance(text, str):
                        final_text = text
                return_code = await process.wait()
            if return_code != 0:
                raise ProviderRequestError("feiyu_headless_exit")
            if self.script_mode and final_text.strip():
                yield final_text.strip()
            elif not streamed and final_text:
                yield final_text
            if not streamed and not final_text:
                raise ProviderRequestError("feiyu_empty_answer")
        except ProviderRequestError:
            raise
        except asyncio.TimeoutError as exc:
            raise ProviderRequestError("feiyu_timeout") from exc
        except OSError as exc:
            raise ProviderRequestError("feiyu_transport_error") from exc
        finally:
            if process.returncode is None:
                process.terminate()
                try:
                    await asyncio.wait_for(process.wait(), timeout=2)
                except asyncio.TimeoutError:
                    process.kill()
                    await process.wait()


class FeiyuGatewayChat:
    """Use the shared, context-preserving Feiyu HTTP gateway."""

    def __init__(self) -> None:
        self.url = os.environ["FEIYU_GATEWAY_URL"].rstrip("/")
        self.timeout = aiohttp.ClientTimeout(
            total=float(os.environ.get("FEIYU_GATEWAY_TIMEOUT_SECONDS", "180")),
            connect=3,
            sock_read=165,
        )

    async def stream(
        self, history: list[dict[str, str]], mode: str, input_mode: str = "ptt"
    ) -> AsyncIterator[str]:
        if not history or history[-1].get("role") != "user":
            raise ProviderRequestError("feiyu_history_missing")
        query = str(history[-1].get("content", "")).strip()
        if not query:
            raise ProviderRequestError("feiyu_query_empty")
        # The gateway owns the shared DSH session and its persistent context.
        # Send only this turn so phone/watch history is not duplicated each turn.
        try:
            async with aiohttp.ClientSession(timeout=self.timeout) as session:
                async with session.post(self.url, json={"query": query}, allow_redirects=False) as response:
                    if response.status != 200:
                        raise ProviderRequestError(f"feiyu_http_{response.status}")
                    try:
                        payload = await response.json(content_type=None)
                    except (ValueError, aiohttp.ContentTypeError) as exc:
                        raise ProviderRequestError("feiyu_invalid_json") from exc
        except ProviderRequestError:
            raise
        except asyncio.TimeoutError as exc:
            raise ProviderRequestError("feiyu_timeout") from exc
        except aiohttp.ClientError as exc:
            raise ProviderRequestError("feiyu_transport_error") from exc
        if not isinstance(payload, dict) or payload.get("ok") is not True:
            detail = payload.get("error", "") if isinstance(payload, dict) else ""
            structured_code = payload.get("error_code", "") if isinstance(payload, dict) else ""
            if not isinstance(structured_code, str):
                structured_code = ""
            raise ProviderRequestError(_feiyu_failure_code(str(detail), structured_code))
        answer = payload.get("answer")
        if not isinstance(answer, str) or not answer.strip():
            raise ProviderRequestError("feiyu_empty_answer")
        yield answer.strip()
