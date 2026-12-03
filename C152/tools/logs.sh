#!/bin/bash
# C152 end-to-end log viewer (runs on the box, reads the server's structured Bridge log over ssh).
# Usage:
#   logs.sh                    last 60 events (all sessions)
#   logs.sh -n 200             last 200 events
#   logs.sh -s 18adee7d        only that session (Bridge session id, 8 chars; also matches device boot=)
#   logs.sh -r 1574935d        only that round/turn id (rid) or listen stream id (stm)
#   logs.sh --rounds [-n N]    only round_summary / session start+end / failures  (one line per round)
#   logs.sh --dev              include device-side lines (ev=dev, uploaded by the watch via device.log)
#   logs.sh --since 13:20      only lines whose ts >= HH:MM today (Asia/Shanghai)
#   logs.sh --raw              print raw lines instead of the aligned timeline
#   logs.sh --journal          also show last journald lines of the service (errors/tracebacks)
# Log: /var/lib/c152-bridge/logs/bridge-events.log(.1-.5)  (5 MB x 6). Times are Asia/Shanghai (+08:00).
# Lines never contain tokens, WiFi passwords, audio or transcripts (redacted in the Bridge).
N=60; SID=; RID=; ROUNDS=0; DEV=0; RAW=0; SINCE=; JOURNAL=0
while [ $# -gt 0 ]; do case "$1" in
  -n) N=$2; shift 2;; -s) SID=$2; shift 2;; -r) RID=$2; shift 2;;
  --rounds) ROUNDS=1; shift;; --dev) DEV=1; shift;; --raw) RAW=1; shift;;
  --since) SINCE=$2; shift 2;; --journal) JOURNAL=1; shift;;
  -h|--help) sed -n 2,16p "$0"; exit 0;; *) echo "unknown arg $1" >&2; exit 2;; esac; done
# only [0-9a-f-] allowed in ids so nothing odd reaches the remote shell
for v in "$SID" "$RID"; do [[ "$v" =~ ^[0-9a-fA-F-]*$ ]] || { echo "bad id" >&2; exit 2; }; done
[[ "$N" =~ ^[0-9]+$ ]] || exit 2
REMOTE='sudo bash -c "cd /var/lib/c152-bridge/logs && cat \$(ls -1tr bridge-events.log.* 2>/dev/null | sort -t. -k3 -rn) bridge-events.log 2>/dev/null"'
[ $JOURNAL = 1 ] && REMOTE="$REMOTE; echo '--journal--'; sudo journalctl -u c152-bridge -n 25 --no-pager -o short-iso 2>&1 | cut -c1-240"
fetch() {
  local C=/home/box/.ssh/config i
  for i in 1 2; do ssh -F $C -o ConnectTimeout=8 fbfd "$REMOTE" 2>/dev/null && return 0; rm -f /home/box/.ssh/cm/fbfd-*; done
  for i in $(seq 1 25); do ssh -F $C fbfd-direct "$REMOTE" 2>/dev/null && return 0; sleep 2; done
  echo "logs.sh: cannot reach server" >&2; return 1
}
fetch | SID="$SID" RID="$RID" ROUNDS=$ROUNDS DEV=$DEV RAW=$RAW SINCE="$SINCE" N="$N" python3 -c '
import os,sys,re,datetime
SID,RID=os.environ["SID"],os.environ["RID"]; rounds=os.environ["ROUNDS"]=="1"; dev=os.environ["DEV"]=="1"
raw=os.environ["RAW"]=="1"; since=os.environ["SINCE"]; n=int(os.environ["N"])
lines=sys.stdin.read().splitlines(); jr=[]
if "--journal--" in lines:
    k=lines.index("--journal--"); jr=lines[k+1:]; lines=lines[:k]
out=[]; prev=None
for l in lines:
    if not l.startswith("ts="): continue
    kv=dict(re.findall(r"(\w+)=(\S+)",l))
    ev=kv.get("ev","")
    if SID and kv.get("sid")!=SID and kv.get("boot")!=SID: continue
    if RID and RID not in (kv.get("rid"),kv.get("stm")): continue
    if ev=="dev" and not (dev or SID): continue
    if since and kv["ts"][11:16]<since: continue
    if rounds and ev not in ("round_summary","session_start","session_end","auth_fail","session_rejected","bridge_start","brain_fail","listen_fail","uplink_stall"): continue
    out.append((l,kv))
out=out[-n:]
for l,kv in out:
    if raw: print(l); continue
    evn=kv.get("ev",""); ts=kv["ts"]; t=datetime.datetime.fromisoformat(ts)
    d="" if prev is None else "+%.3fs"%((t-prev).total_seconds()); prev=t
    rest=" ".join(f"{k}={v}" for k,v in re.findall(r"(\w+)=(\S+)",l) if k not in ("ts","ev","sid","stm","rid"))
    ids=" ".join(f"{k}={kv[k]}" for k in ("sid","stm","rid") if k in kv)
    flag=" <== FAIL" if ("result=fail" in l or "result=aborted" in l or kv.get("ev","").endswith("_fail") or kv.get("ev")=="uplink_stall") else ""
    print(f"{ts[11:23]} {d:>10}  {evn:<20} {ids:<40} {rest[:150]}{flag}")
print(f"-- {len(out)} events (Asia/Shanghai)")
if jr: print("\n".join(jr))
'
