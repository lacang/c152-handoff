"""Seeduplex function-calling tools for the 日常陪伴 (companion) end-to-end brain.

Tools: delegate_to_hermes / delegate_to_feiyu (hand a task to the existing text brains),
get_time (Asia/Shanghai) and get_weather (wttr.in, no key). Results are returned to
Seeduplex as JSON strings. Nothing here logs task text, answers or secrets.
"""
from __future__ import annotations

import asyncio
import json
import os
import time
from datetime import datetime
from typing import Any, Awaitable, Callable
from urllib.parse import quote
from zoneinfo import ZoneInfo

import aiohttp

TZ = ZoneInfo("Asia/Shanghai")
WEEKDAYS = "一二三四五六日"
LABELS = {"hermes": "Hermes", "feiyu": "大肥鱼"}

TOOL_SPECS: list[dict[str, Any]] = [
    {
        "type": "function",
        "name": "delegate_to_hermes",
        "description": "把需要真正去做的任务交给 Hermes 工作台：查资料、调研分析、写作总结、联网、操作软件或文件、"
                       "任何复杂或需要执行动作的请求。task 里完整写明用户的需求和必要背景。耗时可能几十秒。",
        "parameters": {
            "type": "object",
            "properties": {"task": {"type": "string", "description": "完整的任务描述，中文"}},
            "required": ["task"],
        },
    },
    {
        "type": "function",
        "name": "delegate_to_feiyu",
        "description": "把请求交给大肥鱼（与手机端共享上下文的助理）处理，适用于用户点名大肥鱼，"
                       "或属于大肥鱼的日常助理事务。task 里完整写明用户的需求。",
        "parameters": {
            "type": "object",
            "properties": {"task": {"type": "string", "description": "完整的请求描述，中文"}},
            "required": ["task"],
        },
    },
    {
        "type": "function",
        "name": "get_time",
        "description": "获取当前北京时间、日期和星期。用户问现在几点、今天几号、星期几时调用。",
        "parameters": {"type": "object", "properties": {}},
    },
    {
        "type": "function",
        "name": "get_weather",
        "description": "查询某城市当前天气和今明两天预报。用户没说城市时默认北京。",
        "parameters": {
            "type": "object",
            "properties": {"city": {"type": "string", "description": "城市名，中文或英文，默认北京"}},
        },
    },
]
TOOL_NAMES = frozenset(spec["name"] for spec in TOOL_SPECS)


def tools_enabled() -> bool:
    return os.environ.get("C152_COMPANION_TOOLS", "1").strip().lower() not in ("0", "false", "off", "no")


def _timeout() -> float:
    try:
        return max(5.0, min(170.0, float(os.environ.get("C152_TOOL_TIMEOUT_SECONDS", "75"))))
    except ValueError:
        return 75.0


def _out(ok: bool, **fields: Any) -> tuple[bool, str]:
    return ok, json.dumps({"ok": ok, **fields}, ensure_ascii=False, separators=(",", ":"))


def get_time_text(now: datetime | None = None) -> str:
    now = now or datetime.now(TZ)
    return (f"{now.year}年{now.month}月{now.day}日 星期{WEEKDAYS[now.weekday()]} "
            f"{now.hour}点{now.minute:02d}分（北京时间）")


async def get_weather(city: str) -> tuple[bool, str]:
    city = (city or "").strip()[:30] or "北京"
    url = f"https://wttr.in/{quote(city, safe='')}?format=j1&lang=zh"
    try:
        timeout = aiohttp.ClientTimeout(total=9, connect=4)
        async with aiohttp.ClientSession(timeout=timeout) as session:
            async with session.get(url, headers={"User-Agent": "c152-bridge"}, allow_redirects=False) as resp:
                if resp.status in (404, 500):
                    return _out(False, error="city_not_found", message="没有查到这个城市的天气")
                if resp.status != 200:
                    return _out(False, error=f"weather_http_{resp.status}", message="天气服务暂时不可用")
                data = await resp.json(content_type=None)
        cur = data["current_condition"][0]

        def desc(item: dict) -> str:
            for key in ("lang_zh", "weatherDesc"):
                values = item.get(key)
                if isinstance(values, list) and values and isinstance(values[0], dict) and values[0].get("value"):
                    return str(values[0]["value"])
            return ""

        days = []
        for day, label in zip(data.get("weather", [])[:2], ("今天", "明天")):
            hourly = day.get("hourly") or []
            noon = hourly[4] if len(hourly) > 4 else (hourly[0] if hourly else {})
            days.append({"day": label, "min_c": day.get("mintempC"), "max_c": day.get("maxtempC"),
                         "weather": desc(noon) if noon else "",
                         "rain_chance_pct": noon.get("chanceofrain") if noon else None})
        return _out(True, city=city, now={
            "weather": desc(cur), "temp_c": cur.get("temp_C"), "feels_like_c": cur.get("FeelsLikeC"),
            "humidity_pct": cur.get("humidity"), "wind_kmh": cur.get("windspeedKmph")}, forecast=days)
    except asyncio.TimeoutError:
        return _out(False, error="weather_timeout", message="天气服务超时")
    except (aiohttp.ClientError, KeyError, IndexError, ValueError, TypeError):
        return _out(False, error="weather_failed", message="没有查到这个城市的天气")


class ToolRunner:
    """Executes tool calls for one device session."""

    def __init__(self, chats: dict[str, Any],
                 record: Callable[[str, str, str], None] | None = None) -> None:
        self.chats = chats
        self.record = record

    async def run(self, name: str, args: dict[str, Any]) -> tuple[bool, str]:
        try:
            if name == "get_time":
                return _out(True, time=get_time_text())
            if name == "get_weather":
                city = args.get("city") if isinstance(args.get("city"), str) else ""
                return await get_weather(city)
            if name == "delegate_to_hermes":
                return await self._delegate("hermes", args.get("task"))
            if name == "delegate_to_feiyu":
                return await self._delegate("feiyu", args.get("task"))
            return _out(False, error="unknown_tool", message="没有这个工具")
        except asyncio.CancelledError:
            raise
        except Exception as exc:  # never leak provider text; type only
            return _out(False, error=type(exc).__name__[:40], message="工具执行出错了")

    async def _delegate(self, mode: str, task: Any) -> tuple[bool, str]:
        label = LABELS[mode]
        if not isinstance(task, str) or not task.strip():
            return _out(False, error="task_empty", message="没有收到要转交的内容")
        chat = self.chats.get(mode)
        if chat is None:
            return _out(False, error="brain_unavailable", message=f"{label}当前不可用")
        task = task.strip()[:2000]
        parts: list[str] = []

        async def go() -> None:
            async for fragment in chat.stream([{"role": "user", "content": task}], mode, "ptt"):
                parts.append(fragment)

        try:
            await asyncio.wait_for(go(), timeout=_timeout())
        except asyncio.TimeoutError:
            return _out(False, error="timeout", message=f"{label}处理太久，没有拿到结果，请用户稍后再试")
        except Exception as exc:
            code = getattr(exc, "code", None) or type(exc).__name__
            return _out(False, error=str(code)[:40], message=f"{label}这次没有处理成功")
        answer = "".join(parts).strip()
        if not answer:
            return _out(False, error="empty_answer", message=f"{label}没有返回内容")
        answer = answer[:1500]
        if self.record is not None:
            try:
                self.record(mode, task, answer)
            except Exception:
                pass
        return _out(True, source=label, result=answer)


def parse_args(raw: Any) -> dict[str, Any]:
    if isinstance(raw, dict):
        return raw
    if isinstance(raw, str) and raw.strip():
        try:
            value = json.loads(raw)
            return value if isinstance(value, dict) else {}
        except ValueError:
            return {}
    return {}
