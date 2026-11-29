#!/usr/bin/env bash
# Measures input -> screen latency in the running app (debug builds): writes
# <data>/config.txt (debug=1 plus the given key=value lines), relaunches,
# waits for Home, sends 12 arrow keys through inject.txt and reports the
# latency lines of the log (input.cc LatencyMark, window_gl.cc).
#   tools/measure-latency.sh <name> [key=value ...]
# Note: it replaces config.txt; restore it afterwards.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
N="/mnt/c/Program Files (x86)/HP webOS/SDK/bin/novacom.exe"
if [ -z "${DEVICE:-}" ]; then
  DEVICE=$("$N" -l 2>/dev/null | tr -d '\r' | awk 'NF>=2{print $2}')
  [ "$(printf '%s\n' "$DEVICE" | grep -c .)" -eq 1 ] || { echo "set DEVICE=<nduid>" >&2; exit 1; }
fi
export DEVICE
name=$1; shift
D=/media/cryptofs/apps/usr/palm/applications/com.youtube.touchpad/data
tmp=$(mktemp -d)
{ echo debug=1; for kv in "$@"; do echo "$kv"; done; } > "$tmp/config.txt"
{ for k in RIGHT RIGHT RIGHT LEFT LEFT LEFT DOWN DOWN UP UP RIGHT LEFT; do echo "key $k"; echo "wait 1500"; done; } > "$tmp/keys.txt"
timeout 60 "$here/tools/run-spike.sh" close app >/dev/null
timeout 30 "$N" -d "$DEVICE" put "file://$D/config.txt" < "$tmp/config.txt"
"$here/tools/measure-launch.sh" 20 "$name" >/dev/null 2>&1 || true
timeout 30 "$N" -d "$DEVICE" put "file://$D/inject.txt" < "$tmp/keys.txt"
sleep 26
timeout 60 "$N" -d "$DEVICE" get "file://$D/log.txt" | tr -d '\r' > "$here/app/logs/$name.log"
rm -rf "$tmp"
grep -o 'input -> screen [0-9]* ms' "$here/app/logs/$name.log" | awk '{print $4}' > "$here/app/logs/$name.lat"
echo "$name ($*): fully drawn $(grep -o '\[ *[0-9.]*\] graphics: Cobalt reports' "$here/app/logs/$name.log" | grep -o '[0-9.]*' | head -1) s;" \
  "latencies ms: $(tr '\n' ' ' < "$here/app/logs/$name.lat")"
sort -n "$here/app/logs/$name.lat" | awk '{a[NR]=$1; s+=$1} END {if (NR) printf "  n=%d median=%d mean=%d\n", NR, a[int((NR+1)/2)], s/NR}'
