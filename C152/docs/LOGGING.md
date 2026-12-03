# C152 logging / observability (one voice round, device -> server -> device)

## Ids (join key across every log line)
- `sid`  Bridge session id (8 hex chars of the session uuid); one per WebSocket connection. Device `session.start` carries `boot_id`, so a boot's lines are `boot=<id>`.
- `stm`  listen stream id (continuous-listen run: `listen.mode.set` ... `listen.stop`).
- `rid`  round/turn id (the utterance id from ASR in continuous mode, `turn_id` in PTT).

## Where
| What | Where | Retention |
|---|---|---|
| Bridge structured events (one line per event, `ts=` Asia/Shanghai) | server `/var/lib/c152-bridge/logs/bridge-events.log` (+ `.1`-`.5`), owner c152-bridge, 0640 | 5 MB x 6 files, in-process rotation |
| Same lines + legacy text + tracebacks | journald `journalctl -u c152-bridge` | system default (recommended: `SystemMaxUse=1G`, not applied) |
| Device events | serial 115200 (every line also stored in a 64-entry PSRAM ring) and uploaded as `device.log` -> Bridge writes them as `ev=dev` lines | ring replayed after reconnect |
| nginx | `access_log off` for the WSS vhost (no per-request trail by design) | - |

## Events (`ev=`)
Session: `bridge_start obs_ready ws_session session_start session_end auth_fail session_rejected`.
Messages: `up` (device->bridge control), `down` (bridge->device), `dev` (device-side line), `dev_dropped`, `playback`.
Round: `uplink_first uplink uplink_stall listen_voice_connected speech_start speech_stop asr_result brain_done brain_fail tts_done tts_silent listen_fail listen_end`.
Verdict: `round_summary result=ok|fail|cancelled|degraded|aborted at=<stage> code=<err> speech_to_asr_ms brain_ms tts_first_ms tts_play_ms total_ms`.
Never logged: tokens, WiFi passwords, audio, transcripts (keys that look secret are dropped; device lines are sanitized).

## Reading a round
`C152/tools/logs.sh --rounds` (one line per round/session), then `logs.sh -r <rid>` or `logs.sh -s <sid> --dev` for the full timeline.
A healthy continuous round reads: `up listen.mode.set` -> `down listen.accepted` -> `down listen.ready` -> `uplink_first` -> `speech_start` -> `speech_stop` -> `asr_result` -> `brain_done` -> `down tts.start` -> `tts_done` -> `down tts.end` -> `playback` (device) -> `round_summary result=ok`.
The first missing step is where it broke; `round_summary at=` names it.

## Device (firmware) lines
`C152_BOOT HB(30 s: rssi heap psram ws ready listen tts recon txq rxq) UI_STATE PAGE MIC SPEAKER BRIDGE_READY BRIDGE_SOCKET_CONNECTED BRIDGE_SESSION_READY TX(5 s) TX_CTRL RX TTS_RX PLAYBACK`.

## Revert (server)
Backup of the pre-change code: `/var/lib/c152-bridge/backups/20261203-obs-logging/`.
`sudo cp /var/lib/c152-bridge/backups/20261203-obs-logging/app.py /opt/c152-bridge/c152_bridge/app.py && sudo rm /opt/c152-bridge/c152_bridge/obs.py && sudo systemctl restart c152-bridge` (optional: `sudo rm -r /var/lib/c152-bridge/logs`).
