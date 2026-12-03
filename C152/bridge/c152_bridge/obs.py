"""Structured, redacted, one-line observability events for the C152 Bridge.

Logging only. Nothing here may change Bridge behaviour: every public function
swallows its own errors. Format (key=value, one line, no free text):

  ts=2026-12-03T13:25:01.123+08:00 ev=<stage> sid=<8> stm=<8> rid=<8> k=v ...

sid = Bridge session id, stm = continuous listen stream id, rid = round
(utterance / turn) id. Device-originated lines are prefixed ``dev_`` and carry
the device uptime (``up_ms``) plus the estimated wall time ``dts``.

Never logged: tokens, passwords, Authorization headers, API keys, transcript
or reply text, audio bytes. Values are sanitised and length-capped here.
"""
from __future__ import annotations

import logging
import logging.handlers
import os
import re
import time
from datetime import datetime, timedelta, timezone

OBS = logging.getLogger("c152_bridge.obs")
_TZ = timezone(timedelta(hours=8))  # Asia/Shanghai
LOG_DIR = os.environ.get("C152_OBS_DIR", "/var/lib/c152-bridge/logs")
LOG_FILE = "bridge-events.log"
MAX_BYTES = int(os.environ.get("C152_OBS_MAX_BYTES", str(5 * 1024 * 1024)))
BACKUPS = int(os.environ.get("C152_OBS_BACKUPS", "5"))

_SECRET_KEY = re.compile(r"(token|passw|secret|api[_-]?key|authorization|bearer|cookie|credential|text|transcript|reply|ssid)", re.I)
_BAD_CHARS = re.compile(r"[^A-Za-z0-9_.:/@+\-=,%\[\]()]")
_LONG_BLOB = re.compile(r"[A-Za-z0-9+/_\-]{32,}={0,2}")
_INLINE_SECRET = re.compile(r"(token|passw\w*|secret|api[_-]?key|authorization|bearer)\s*[=:]\s*\S+", re.I)
_UUID = re.compile(r"[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}")


def now_iso(epoch: float | None = None) -> str:
    dt = datetime.fromtimestamp(time.time() if epoch is None else epoch, _TZ)
    return dt.strftime("%Y-%m-%dT%H:%M:%S.") + f"{dt.microsecond // 1000:03d}+08:00"


def short(identifier) -> str:
    """First 8 chars of an id (uuid) for compact correlation; '-' when empty."""
    if not identifier or not isinstance(identifier, str):
        return "-"
    return re.sub(r"[^0-9A-Za-z]", "", identifier)[:8] or "-"


def clean(value, limit: int = 80) -> str:
    """Render any value as a single safe token."""
    text = str(value)
    text = _INLINE_SECRET.sub("<redacted>", text)
    text = _LONG_BLOB.sub("<blob>", text)
    text = _BAD_CHARS.sub("_", text.strip())[:limit]
    return text or "-"


def ev(stage: str, *, sid=None, stm=None, rid=None, **fields) -> None:
    try:
        parts = [f"ts={now_iso()}", f"ev={clean(stage, 40)}"]
        if sid is not None:
            parts.append(f"sid={short(sid)}")
        if stm is not None:
            parts.append(f"stm={short(stm)}")
        if rid is not None:
            parts.append(f"rid={short(rid)}")
        for key, value in fields.items():
            if value is None:
                continue
            if _SECRET_KEY.search(key):
                continue  # drop, never log
            if isinstance(value, float):
                value = f"{value:.1f}"
            parts.append(f"{clean(key, 24)}={clean(value, 140 if key == 'msg' else 80)}")
        OBS.info(" ".join(parts))
    except Exception:  # logging must never break the Bridge
        pass


def device_line(raw) -> str:
    """Sanitise one device-supplied diagnostic line (``NAME k=v k=v``)."""
    text = str(raw)[:160]
    text = _INLINE_SECRET.sub("<redacted>", text)
    text = _UUID.sub(lambda m: m.group(0)[:8], text)  # ids shortened, correlation kept
    text = _LONG_BLOB.sub("<blob>", text)
    text = re.sub(r"[^\x20-\x7E]", "?", text)
    text = re.sub(r"\s+", "_", text.strip())
    return text[:120] or "-"


def code_versions() -> dict:
    """Short sha256 of the running Bridge source files (to spot repo/prod drift)."""
    import hashlib
    out = {}
    base = os.path.dirname(os.path.abspath(__file__))
    for key, name in (("app", "app.py"), ("voice", "doubao_voice.py"), ("prov", "providers.py"), ("obs", "obs.py")):
        try:
            with open(os.path.join(base, name), "rb") as handle:
                out[key] = hashlib.sha256(handle.read()).hexdigest()[:10]
        except Exception:
            out[key] = "?"
    return out


def setup() -> None:
    """Attach a size-capped rotating file handler (no-op if the dir is unwritable)."""
    try:
        OBS.setLevel(logging.INFO)
        if any(isinstance(h, logging.handlers.RotatingFileHandler) for h in OBS.handlers):
            return
        os.makedirs(LOG_DIR, mode=0o750, exist_ok=True)
        handler = logging.handlers.RotatingFileHandler(
            os.path.join(LOG_DIR, LOG_FILE), maxBytes=MAX_BYTES, backupCount=BACKUPS, encoding="utf-8"
        )
        handler.setFormatter(logging.Formatter("%(message)s"))
        OBS.addHandler(handler)
        os.chmod(os.path.join(LOG_DIR, LOG_FILE), 0o640)
        ev("obs_ready", file=LOG_FILE, max_mb=MAX_BYTES // (1024 * 1024), keep=BACKUPS)
    except Exception as exc:  # keep journald-only logging
        try:
            OBS.warning("ts=%s ev=obs_file_disabled err=%s", now_iso(), type(exc).__name__)
        except Exception:
            pass


class Rounds:
    """Derives one summary line per voice round from the control events the
    Bridge already sends, so PTT and continuous flows are both covered without
    touching their control flow."""

    def __init__(self, sid: str) -> None:
        self.sid = sid
        self.rounds: dict[str, dict] = {}
        self.pending_speech_at: float | None = None
        self.count = 0
        self.ok = 0

    def speech_started(self) -> None:
        self.pending_speech_at = time.monotonic()

    def _r(self, rid: str) -> dict:
        r = self.rounds.get(rid)
        if r is None:
            r = {"t0": time.monotonic(), "stage": "start", "marks": {}, "flags": set()}
            self.rounds[rid] = r
        return r

    def set_route(self, rid: str, route: str) -> None:
        self._r(rid)["route"] = route

    def mark(self, rid: str, name: str, now: float | None = None) -> None:
        r = self._r(rid)
        r["marks"].setdefault(name, time.monotonic() if now is None else now)

    def flag(self, rid: str, name: str) -> None:
        self._r(rid)["flags"].add(name)

    def on_event(self, kind: str, rid: str, code: str = "", stm=None) -> None:
        """Called for every control event sent to the device that carries a turn id."""
        if not rid:
            return
        now = time.monotonic()
        if kind == "turn.accepted":
            r = self._r(rid)
            r["marks"].setdefault("speech", now)
            r["stage"] = "accepted"
        elif kind == "asr.final":
            r = self._r(rid)
            if self.pending_speech_at is not None:
                r["marks"].setdefault("speech", self.pending_speech_at)
                self.pending_speech_at = None
            r["marks"].setdefault("asr", now)
            r["stage"] = "asr"
            r["stm"] = stm
        elif kind == "assistant.text.delta":
            r = self._r(rid)
            if "brain" not in r["marks"]:
                r["marks"]["brain"] = now
                r["stage"] = "brain"
        elif kind == "tts.start":
            r = self._r(rid)
            r["marks"].setdefault("tts_first", now)
            r["stage"] = "tts"
        elif kind == "tts.end":
            self._r(rid)["marks"].setdefault("tts_end", now)
        elif kind == "turn.completed":
            self.finish(rid, "ok", "", now)
        elif kind in ("turn.error", "error"):
            self.finish(rid, "fail", code or kind, now)
        elif kind in ("turn.cancelled", "tts.cancelled"):
            self.finish(rid, "cancelled", code or kind, now)

    def finish(self, rid: str, result: str, code: str, now: float | None = None) -> None:
        r = self.rounds.pop(rid, None)
        if r is None:
            return
        now = time.monotonic() if now is None else now
        m = r["marks"]
        t0 = m.get("speech", r["t0"])

        def ms(a: str, b: str) -> float | None:
            if a in m and b in m:
                return max(0.0, (m[b] - m[a]) * 1000)
            return None

        if result == "ok" and "brain_fail" in r["flags"]:
            result_out, at = "degraded", "brain"
        elif result == "ok":
            result_out, at = "ok", "-"
        else:
            result_out, at = result, r["stage"]
        self.count += 1
        if result_out == "ok":
            self.ok += 1
        ev(
            "round_summary", sid=self.sid, stm=r.get("stm"), rid=rid,
            result=result_out, at=at, code=code or None, route=r.get("route", "pipeline"),
            speech_to_asr_ms=ms("speech", "asr"), brain_ms=ms("asr", "brain"),
            tts_first_ms=ms("brain", "tts_first"), tts_play_ms=ms("tts_first", "tts_end"),
            total_ms=(now - t0) * 1000,
        )

    def abort_all(self, why: str) -> None:
        for rid in list(self.rounds):
            self.finish(rid, "aborted", why)
