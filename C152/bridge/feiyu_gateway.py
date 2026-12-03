#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""大肥鱼 HTTP 网关：HTTP POST /ask -> dsh headless（大肥鱼人格），供手机网页/对讲机共用。

- key 只从 600 文件读入进程环境变量，不打印、不写日志、不进响应。
- 复用真实 sessionId 做多轮上下文（第一次不带 --session-id 建会话，从 --json 抓 id）。
- 无第三方依赖，仅标准库。监听 0.0.0.0 仅为让宿主机 nginx 经容器 IP 反代，不映射公网端口。
"""
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DSH = "/opt/data/.dsh_npm/bin/dsh"
KEY_FILE = "/opt/data/.hunyuan_key"
ARK_KEY_FILE = "/opt/data/.ark_key"
SESSION_STATE_FILE = "/opt/data/.dsh/feiyu_gateway_session.json"
TIMEOUT = 90

_env = None
_session = {"id": None}
_ask_lock = threading.Lock()


class GatewayError(RuntimeError):
    """A content-free error category safe to return to the Bridge."""

    MESSAGES = {
        "timeout": "request timed out",
        "auth": "authentication failed",
        "quota": "quota exceeded",
        "headless_exit": "headless exit code",
        "empty_answer": "no answer",
        "session_error": "session error",
        "task_error": "task failed",
    }

    def __init__(self, code, retryable=False):
        self.code = code if code in self.MESSAGES else "task_error"
        self.safe_message = self.MESSAGES[self.code]
        self.retryable = retryable
        super().__init__(self.safe_message)


def _failure_code(detail):
    value = str(detail).lower()
    if "timeout" in value or "timed out" in value or "超时" in value:
        return "timeout"
    if any(term in value for term in (
        "unauthorized", "forbidden", "401", "403", "api key", "credential",
        "missing_credential", "鉴权", "密钥",
    )):
        return "auth"
    if any(term in value for term in (
        "429", "rate limit", "quota", "billing", "额度", "限流", "余额",
    )):
        return "quota"
    if any(term in value for term in (
        "does not exist", "unknown session", "session not found", "no such session",
        "no answer", "无回复", "returned no answer",
    )):
        return "session_error" if any(term in value for term in (
            "does not exist", "unknown session", "session not found", "no such session",
        )) else "empty_answer"
    if "session" in value or "会话" in value:
        return "session_error"
    if "exit code" in value or "退出码" in value:
        return "headless_exit"
    return "task_error"


def _stderr_kind(stderr):
    """Return a safe, content-free class for DSH process diagnostics."""
    value = str(stderr).lower()
    groups = (
        ("missing_credential", ("missing_credential", "api key not found", "no api key", "credential")),
        ("auth_rejected", ("401", "403", "unauthorized", "forbidden", "invalid api key")),
        ("quota_rejected", ("429", "rate limit", "quota", "insufficient balance")),
        ("dns_failure", ("enotfound", "getaddrinfo", "dns")),
        ("network_failure", ("econnrefused", "econnreset", "etimedout", "fetch failed", "network error")),
        ("module_failure", ("err_module_not_found", "cannot find module", "module not found")),
        ("config_failure", ("invalid config", "configuration error", "unknown provider", "unknown model")),
        ("permission_failure", ("eacces", "eperm", "permission denied")),
    )
    for name, markers in groups:
        if any(marker in value for marker in markers):
            return name
    return "unclassified" if value.strip() else "empty"


def _load_environment():
    env = os.environ.copy()
    env.update({
        "DSH_TELEMETRY_DISABLED": "1",
        "DSH_HOME": "/opt/data/.dsh",
        "http_proxy": "http://127.0.0.1:7890",
        "https_proxy": "http://127.0.0.1:7890",
        # The active DSH profile routes DeepSeek through Ark. Hunyuan is its
        # configured alternate provider; keep each credential in its own env.
        "ARK_API_KEY": Path(ARK_KEY_FILE).read_text().strip(),
        "HUNYUAN_API_KEY": Path(KEY_FILE).read_text().strip(),
    })
    return env


def _save_session_id(session_id):
    if not isinstance(session_id, str) or not re.fullmatch(r"[A-Za-z0-9_.:-]{1,256}", session_id):
        return
    path = Path(SESSION_STATE_FILE)
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as state_file:
        json.dump({"session_id": session_id}, state_file)
        state_file.write("\n")
        state_file.flush()
        os.fsync(state_file.fileno())
    os.chmod(temporary, 0o600)
    os.replace(temporary, path)
    os.chmod(path, 0o600)


def _load_session_id():
    try:
        payload = json.loads(Path(SESSION_STATE_FILE).read_text(encoding="utf-8"))
    except (OSError, ValueError, TypeError):
        return None
    session_id = payload.get("session_id") if isinstance(payload, dict) else None
    if isinstance(session_id, str) and re.fullmatch(r"[A-Za-z0-9_.:-]{1,256}", session_id):
        return session_id
    return None


def _clear_session_id():
    _session["id"] = None
    try:
        Path(SESSION_STATE_FILE).unlink()
    except FileNotFoundError:
        pass


def _log_dsh_failure(code, exit_code, stderr_bytes, final_present, stderr_kind="empty"):
    # Keep enough evidence to diagnose a failed headless run without exposing
    # the user's prompt, model output, stderr text, session ID, or credentials.
    print(
        "feiyu_dsh_failure code=%s exit_code=%s stderr_bytes=%d stderr_kind=%s final_present=%s"
        % (code, exit_code, stderr_bytes, stderr_kind, str(bool(final_present)).lower()),
        file=sys.stderr,
        flush=True,
    )


def _run(args):
    if _env is None:
        raise RuntimeError("gateway environment is not initialized")
    try:
        p = subprocess.run(
            [DSH, "headless", "--json"] + args,
            capture_output=True, text=True, timeout=TIMEOUT,
            env=_env, cwd="/opt/data",
        )
    except subprocess.TimeoutExpired as exc:
        _log_dsh_failure("timeout", "timeout", 0, False)
        raise GatewayError("timeout") from exc
    sid, final_text, reason = None, "", None
    for line in p.stdout.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            ev = json.loads(line)
        except Exception:
            continue
        t = ev.get("type")
        if t == "session":
            sid = ev.get("sessionId")
        elif t == "final":
            final_text = ev.get("text") or ""
            reason = ev.get("reason") or {}
    if reason and reason.get("kind") == "error":
        error = reason.get("error") or {}
        if not isinstance(error, dict):
            error = {"message": str(error)}
        detail = " ".join(str(error.get(key, "")) for key in ("code", "type", "message"))
        code = _failure_code(detail)
        _log_dsh_failure(code, p.returncode, len((p.stderr or "").encode("utf-8")), bool(final_text), _stderr_kind(p.stderr))
        raise GatewayError(code)
    if p.returncode != 0 and not final_text:
        code = _failure_code(f"{p.stderr} exit code {p.returncode}")
        _log_dsh_failure(code, p.returncode, len((p.stderr or "").encode("utf-8")), False, _stderr_kind(p.stderr))
        if code == "session_error" and any(term in (p.stderr or "").lower() for term in (
            "does not exist", "unknown session", "session not found", "no such session",
        )):
            raise GatewayError(code, retryable=True)
        raise GatewayError(code)
    if not final_text:
        _log_dsh_failure("empty_answer", p.returncode, len((p.stderr or "").encode("utf-8")), False, _stderr_kind(p.stderr))
        raise GatewayError("empty_answer")
    if sid:
        _session["id"] = sid
        _save_session_id(sid)
    return final_text


def ask(query):
    # Phone and watch share one DSH session; serialize calls to protect its session ID.
    with _ask_lock:
        if _session["id"]:
            try:
                return _run(["--session-id", _session["id"], query])
            except GatewayError as exc:
                # Retry only when DSH explicitly proves the session ID is absent;
                # in that case the request was rejected before model execution.
                if exc.code == "session_error":
                    _clear_session_id()
                    if exc.retryable:
                        return _run([query])
                raise
        return _run([query])


class Handler(BaseHTTPRequestHandler):
    def _cors(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")

    def do_OPTIONS(self):
        self.send_response(204)
        self._cors()
        self.end_headers()

    def do_GET(self):
        if self.path in ("/", "/health"):
            body = json.dumps({"ok": True, "session": _session["id"]}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self._cors(); self.end_headers(); self.wfile.write(body)
        else:
            self.send_response(404); self.end_headers()

    def do_POST(self):
        if self.path != "/ask":
            self.send_response(404); self.end_headers(); return
        try:
            n = int(self.headers.get("Content-Length", 0))
            data = json.loads(self.rfile.read(n).decode("utf-8"))
            q = (data.get("query") or "").strip()
            if not q:
                raise ValueError("query 不能为空")
            out = json.dumps({"ok": True, "answer": ask(q)}, ensure_ascii=False).encode()
            self.send_response(200)
        except Exception as e:
            code = e.code if isinstance(e, GatewayError) else _failure_code(e)
            message = e.safe_message if isinstance(e, GatewayError) else GatewayError(code).safe_message
            out = json.dumps(
                {"ok": False, "error_code": code, "error": message}, ensure_ascii=False
            ).encode()
            self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self._cors(); self.end_headers(); self.wfile.write(out)

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8650
    _env = _load_environment()
    _session["id"] = _load_session_id()
    print("feiyu gateway on 0.0.0.0:%d" % port, flush=True)
    ThreadingHTTPServer(("0.0.0.0", port), Handler).serve_forever()
