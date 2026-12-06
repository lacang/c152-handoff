#!/usr/bin/env python3
"""Remote C152 health and functional-evidence check.

By default this reads allow-listed redacted telemetry. With --active-hardware
it asks the connected device for a local-only microphone level probe, short
speaker-path tone, haptic pulse, and display refresh. No PCM, transcript, or
model request is uploaded; physical button actuation still requires a person.
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from dataclasses import asdict, dataclass
from datetime import datetime
from statistics import median
from typing import Iterable


LOG_PATH = "/var/lib/c152-bridge/logs/bridge-events.log"
DEVICE_EVENTS = (
    "C152_BOOT|C152_RESET|FACE_INIT|FACE_PERF|FACE_FALLBACK|HB|"
    "DUPLEX_AUDIO_INIT|C152_audio_ready|DUPLEX_LISTEN_START|DUPLEX_LISTEN_STOP|"
    "DUPLEX_LISTEN_FAILED|LISTEN_READY_ACCEPT|LISTEN_ACK_REJECT|MIC_on|MIC_off|"
    "HAPTIC_ON|HAPTIC_OFF|PLAY_PEAK|PTT_STOP|PTT_START_FAILED|BUTTON_A|BUTTON_B|"
    "MODE_SET_[A-Z_]+"
)
BRIDGE_EVENTS = (
    "ws_session|session_end|listen_voice_connected|listen_fail|listen_end|"
    "brain_route|brain_done|brain_fail|tts_done|tts_silent|round_summary"
)
EVENT_RE = re.compile(r"\bev=([A-Za-z0-9_.:-]+)\b")
TS_RE = re.compile(r"\bts=(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d+)?[+-]\d\d:\d\d)")
SID_RE = re.compile(r"\bsid=([A-Za-z0-9-]+)")
BOOT_RE = re.compile(r"\bboot=([A-Za-z0-9-]+)")
MSG_RE = re.compile(r"\bmsg=(\S+)")
FW_RE = re.compile(r"(?:^|_)fw=(\S+)")


@dataclass
class Event:
    timestamp: datetime
    name: str
    sid: str
    boot: str
    msg: str
    raw: str


@dataclass
class Check:
    name: str
    status: str
    detail: str


def parse_events(lines: Iterable[str]) -> list[Event]:
    parsed: list[Event] = []
    for line in lines:
        ts = TS_RE.search(line)
        ev = EVENT_RE.search(line)
        if not ts or not ev:
            continue
        try:
            timestamp = datetime.fromisoformat(ts.group(1))
        except ValueError:
            continue
        parsed.append(Event(
            timestamp=timestamp,
            name=ev.group(1),
            sid=(SID_RE.search(line).group(1) if SID_RE.search(line) else ""),
            boot=(BOOT_RE.search(line).group(1) if BOOT_RE.search(line) else ""),
            msg=(MSG_RE.search(line).group(1) if MSG_RE.search(line) else ""),
            raw=line.strip(),
        ))
    return parsed


def value(msg: str, key: str) -> str | None:
    match = re.search(rf"(?:^|_){re.escape(key)}=([^_ ]+)", msg)
    return match.group(1) if match else None


def fetch_remote(ssh_host: str, log_path: str) -> tuple[str, list[str]]:
    # Values are shell-quoted locally; event patterns are constants and never
    # include user-provided regular expressions.
    from shlex import quote

    log = quote(log_path)
    device = quote(f"ev=dev .*msg=({DEVICE_EVENTS})")
    bridge = quote(f"ev=({BRIDGE_EVENTS})( |$)")
    command = (
        "printf 'SERVER_EPOCH '; date +%s; "
        "printf 'SERVICE '; sudo -n systemctl is-active c152-bridge.service 2>/dev/null || true; "
        f"sudo -n tail -n 20000 {log} | grep -E {device} || true; "
        f"sudo -n tail -n 20000 {log} | grep -E {bridge} || true"
    )
    result = subprocess.run(
        ["ssh", "-o", "BatchMode=yes", ssh_host, command],
        text=True,
        capture_output=True,
        timeout=30,
        check=False,
    )
    if result.returncode:
        raise RuntimeError(f"SSH/read failed (exit {result.returncode}): {result.stderr.strip()[:200]}")
    lines = result.stdout.splitlines()
    meta = "\n".join(line for line in lines if line.startswith(("SERVER_EPOCH ", "SERVICE ")))
    records = [line for line in lines if " ev=" in line]
    return meta, records


def trigger_active_hardware_test(ssh_host: str) -> dict:
    from shlex import quote

    code = (
        "import json,socket; s=socket.socket(socket.AF_UNIX); s.settimeout(55); "
        "s.connect('/var/lib/c152-bridge/diagnostics.sock'); "
        "s.sendall(b'{\\\"command\\\":\\\"selftest\\\"}\\n'); "
        "f=s.makefile('rb'); print(f.readline().decode(),end='')"
    )
    command = f"sudo -n python3 -c {quote(code)}"
    result = subprocess.run(
        ["ssh", "-o", "BatchMode=yes", ssh_host, command],
        text=True, capture_output=True, timeout=60, check=False,
    )
    if result.returncode:
        raise RuntimeError(f"active hardware test failed (exit {result.returncode}): {result.stderr.strip()[:200]}")
    try:
        payload = json.loads(result.stdout)
    except json.JSONDecodeError as exc:
        raise RuntimeError("active hardware test returned invalid JSON") from exc
    if not isinstance(payload, dict):
        raise RuntimeError("active hardware test returned invalid result")
    return payload


def run_live_provider_test(ssh_host: str, voice_only: bool = False) -> dict:
    from shlex import quote

    shell = (
        "set -a; . /etc/c152-bridge/bridge.env; . /etc/c152-bridge/doubao.env; "
        "set +a; PYTHONPATH=/opt/c152-bridge "
        "/opt/c152-bridge/.venv/bin/python /opt/c152-bridge/tools/c152_provider_selftest.py"
    )
    if voice_only:
        shell += " --voice-only"
    command = f"sudo -n bash -c {quote(shell)}"
    result = subprocess.run(
        ["ssh", "-o", "BatchMode=yes", ssh_host, command],
        text=True, capture_output=True, timeout=180, check=False,
    )
    if result.returncode:
        raise RuntimeError(f"live provider test failed (exit {result.returncode})")
    try:
        payload = json.loads(result.stdout)
    except json.JSONDecodeError as exc:
        raise RuntimeError("live provider test returned invalid JSON") from exc
    if not isinstance(payload, dict) or not isinstance(payload.get("results"), list):
        raise RuntimeError("live provider test returned invalid result")
    return payload


def evaluate(events: list[Event], server_epoch: float, service_active: bool,
             max_heartbeat_age_s: int = 90, min_idle_fps: int = 8) -> dict:
    devices = [event for event in events if event.name == "dev"]
    boots = [event for event in devices if event.msg.startswith("C152_BOOT_")]
    current_boot = max(boots, key=lambda event: event.timestamp, default=None)
    current_sid = current_boot.sid if current_boot else ""
    boot_id = current_boot.boot if current_boot else ""
    current = [event for event in devices if boot_id and event.boot == boot_id]
    heartbeats = [event for event in current if event.msg.startswith("HB_")]
    latest_hb = max(heartbeats, key=lambda event: event.timestamp, default=None)
    face_init = next((event for event in reversed(current) if event.msg.startswith("FACE_INIT_")), None)
    perf = [event for event in current if event.msg.startswith("FACE_PERF_")]
    fps = [int(value(event.msg, "fps") or 0) for event in perf]
    render_us = [int(value(event.msg, "render_us") or 0) for event in perf]
    heap_values = [int(value(event.msg, "heap") or 0) for event in heartbeats]
    psram_values = [int(value(event.msg, "psram") or 0) for event in heartbeats]
    latest_heartbeat_age = (
        max(0, int(server_epoch - latest_hb.timestamp.timestamp())) if latest_hb else None
    )

    checks: list[Check] = []
    checks.append(Check("Bridge 服务", "PASS" if service_active else "FAIL",
                        "systemd active" if service_active else "服务未处于 active"))
    checks.append(Check("设备启动", "PASS" if current_boot else "FAIL",
                        f"boot={boot_id or '无'} session={current_sid or '无'}"))
    connected = bool(latest_hb and value(latest_hb.msg, "ws") == "1" and value(latest_hb.msg, "rdy") == "1")
    hb_fresh = latest_heartbeat_age is not None and latest_heartbeat_age <= max_heartbeat_age_s
    checks.append(Check("设备在线/WSS", "PASS" if connected and hb_fresh else "FAIL",
                        f"hb_age_s={latest_heartbeat_age} ws={value(latest_hb.msg, 'ws') if latest_hb else '?'} "
                        f"rdy={value(latest_hb.msg, 'rdy') if latest_hb else '?'}"))
    face_ok = bool(face_init and value(face_init.msg, "ok") == "1")
    checks.append(Check("屏幕/人脸初始化", "PASS" if face_ok else "FAIL",
                        f"FACE_INIT ok={value(face_init.msg, 'ok') if face_init else '无记录'}"))
    median_fps = median(fps) if fps else None
    checks.append(Check("闲置动画帧率", "PASS" if median_fps is not None and median_fps >= min_idle_fps else "FAIL",
                        f"median_fps={median_fps} target>={min_idle_fps}; samples={len(fps)}"))
    audio_ready = any(event.msg.startswith("C152_audio_ready=1") for event in current)
    checks.append(Check("设备音频初始化", "PASS" if audio_ready else "FAIL",
                        "duplex audio ready" if audio_ready else "未见 audio_ready=1"))
    memory_ok = bool(heap_values and min(heap_values) >= 50_000 and psram_values and min(psram_values) >= 1_000_000)
    checks.append(Check("内存余量", "PASS" if memory_ok else "FAIL",
                        f"heap_min={min(heap_values) if heap_values else '无'} "
                        f"psram_min={min(psram_values) if psram_values else '无'}"))
    txq = int(value(latest_hb.msg, "txq") or 0) if latest_hb else None
    rxq = int(value(latest_hb.msg, "rxq") or 0) if latest_hb else None
    checks.append(Check("最近音频队列", "PASS" if txq == 0 and rxq == 0 else "WARN",
                        f"txq={txq} rxq={rxq}"))

    current_session = [event for event in events if current_sid and event.sid == current_sid]
    session_names = [event.name for event in current_session]
    has_listen = any(name in session_names for name in ("listen_voice_connected", "listen_end", "listen_fail"))
    has_route = "brain_route" in session_names
    has_tts = "tts_done" in session_names or "tts_silent" in session_names
    has_playback = any(event.msg.startswith("PLAY_PEAK_") for event in current)
    voice_complete = has_listen and has_route and has_tts and has_playback
    checks.append(Check("麦克风→大脑→语音播放", "PASS" if voice_complete else "NOT_TESTED",
                        f"listen={has_listen} route={has_route} tts={has_tts} playback_metric={has_playback}"))
    physical_events = [event for event in current if event.msg.startswith(("BUTTON_A_", "BUTTON_B_", "MIC_on", "MIC_off"))]
    checks.append(Check("实体按键/麦克风动作", "PASS" if physical_events else "NOT_TESTED",
                        f"本次启动后观测到 {len(physical_events)} 个事件"))

    reset_events = [event for event in devices if event.msg.startswith("C152_BOOT_")]
    latest_reset = next((event for event in reversed(current) if event.msg.startswith("C152_RESET_")), None)
    firmware_match = FW_RE.search(current_boot.msg) if current_boot else None
    return {
        "server_epoch": server_epoch,
        "bridge_service_active": service_active,
        "boot_id": boot_id,
        "session_id": current_sid,
        "firmware": firmware_match.group(1) if firmware_match else None,
        "heartbeat_age_s": latest_heartbeat_age,
        "face_fps_median": median_fps,
        "face_render_us_median": median(render_us) if render_us else None,
        "face_samples": len(fps),
        "heap_min": min(heap_values) if heap_values else None,
        "psram_min": min(psram_values) if psram_values else None,
        "reset_reason": value(latest_reset.msg, "name") if latest_reset else None,
        "recent_boot_count_in_buffer": len(reset_events),
        "checks": [asdict(check) for check in checks],
        "summary": {
            "pass": sum(check.status == "PASS" for check in checks),
            "fail": sum(check.status == "FAIL" for check in checks),
            "warn": sum(check.status == "WARN" for check in checks),
            "not_tested": sum(check.status == "NOT_TESTED" for check in checks),
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ssh-host", default="c152server")
    parser.add_argument("--log-path", default=LOG_PATH)
    parser.add_argument("--max-heartbeat-age", type=int, default=90)
    parser.add_argument("--min-idle-fps", type=int, default=8)
    parser.add_argument("--active-hardware", action="store_true",
                        help="explicitly run local mic/speaker/haptic/display checks on an idle device")
    parser.add_argument("--live-providers", action="store_true",
                        help="make small real calls to all configured brains and Doubao TTS/ASR (billable)")
    parser.add_argument("--live-voice-only", action="store_true",
                        help="make a synthetic Doubao TTS/ASR check only (billable)")
    parser.add_argument("--json", action="store_true", help="输出 JSON 报告")
    args = parser.parse_args()
    try:
        meta, records = fetch_remote(args.ssh_host, args.log_path)
        fields = dict(line.split(" ", 1) for line in meta.splitlines() if " " in line)
        server_epoch = float(fields["SERVER_EPOCH"])
        service_active = fields.get("SERVICE", "").strip() == "active"
        report = evaluate(parse_events(records), server_epoch, service_active,
                          args.max_heartbeat_age, args.min_idle_fps)
        if args.active_hardware:
            active = trigger_active_hardware_test(args.ssh_host)
            status = active.get("status", "unknown")
            result_status = "PASS" if status == "ok" else "WARN" if status in ("busy", "offline") else "FAIL"
            report["active_hardware"] = active
            report["checks"].append(asdict(Check(
                "本机麦克风/扬声器/震动/显示自检", result_status,
                f"status={status} mic_n={active.get('mic_probe_samples', 0)} "
                f"rms={active.get('mic_probe_rms', 0)} speaker_samples={active.get('speaker_samples', 0)} "
                f"haptic={active.get('haptic_commanded', False)} face={active.get('face_ready', False)} "
                "扬声器为 I²S 写入验证，实际声压需人工听测",
            )))
            report["summary"] = {
                key: sum(check["status"] == key.upper() for check in report["checks"])
                for key in ("pass", "fail", "warn", "not_tested")
            }
        if args.live_providers or args.live_voice_only:
            live = run_live_provider_test(args.ssh_host, voice_only=args.live_voice_only and not args.live_providers)
            report["live_providers"] = live
            for item in live["results"]:
                label = str(item.get("endpoint", "provider"))
                status = "PASS" if item.get("status") == "pass" else "FAIL"
                details = ", ".join(
                    f"{key}={value}" for key, value in item.items()
                    if key not in ("endpoint", "status", "asr_events") and
                    isinstance(value, (int, float, bool, str))
                )
                report["checks"].append(asdict(Check(label, status, details)))
            report["summary"] = {
                key: sum(check["status"] == key.upper() for check in report["checks"])
                for key in ("pass", "fail", "warn", "not_tested")
            }
    except (OSError, subprocess.SubprocessError, RuntimeError, ValueError, KeyError) as exc:
        print(f"远程检查失败：{exc}", file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    else:
        print(f"C152 远程验收 | 固件 {report['firmware'] or '未知'} | boot {report['boot_id'] or '未知'}")
        for check in report["checks"]:
            print(f"[{check['status']}] {check['name']}: {check['detail']}")
        summary = report["summary"]
        print(f"汇总：通过 {summary['pass']}，失败 {summary['fail']}，警告 {summary['warn']}，未测试 {summary['not_tested']}")
        if args.active_hardware:
            print("说明：自检仅在设备空闲时运行；原始采音留在设备本地并只回传电平统计，不调用模型。短音及短震会实际触发。实体按键仍需人工按压验证。")
        else:
            print("说明：只读取脱敏遥测；不会开麦、播放提示音、切换大脑或调用模型。")
        if args.live_providers:
            print("说明：真实大脑调用与豆包合成/识别已启用，可能产生少量费用；仅发送固定测试短句，回复正文、合成音频及识别正文均不落盘或打印。")
        elif args.live_voice_only:
            print("说明：已调用豆包真实合成与合成语音识别，可能产生少量费用；音频和识别正文仅驻留内存，不落盘或打印。")
    return 1 if report["summary"]["fail"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
