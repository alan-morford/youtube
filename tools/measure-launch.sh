#!/usr/bin/env bash
# Times one launch of the app on the device (debug builds log; release
# builds need debug=1 in <data>/config.txt): closes it, launches it through
# the application manager, waits, and saves the log with the launch offset.
#   tools/measure-launch.sh [seconds to wait, default 40] [log name, default launch]
# The offset is the time from the launch request to the process starting
# (webOS: card, jail, dynamic loader); the log's own times start at main().
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
N="/mnt/c/Program Files (x86)/HP webOS/SDK/bin/novacom.exe"
if [ -z "${DEVICE:-}" ]; then
  DEVICE=$("$N" -l 2>/dev/null | tr -d '\r' | awk 'NF>=2{print $2}')
  [ "$(printf '%s\n' "$DEVICE" | grep -c .)" -eq 1 ] || { echo "set DEVICE=<nduid>" >&2; exit 1; }
fi
wait=${1:-40}
name=${2:-launch}
D=/media/cryptofs/apps/usr/palm/applications/com.youtube.touchpad/data
timeout 60 "$here/tools/run-spike.sh" close app | tail -1
timeout $((wait + 60)) "$N" -d "$DEVICE" run file:///bin/sh <<SCRIPT | tr -d '\r' | tee "$here/app/logs/$name.timing"
cat > /tmp/yt-measure.sh <<'INNER'
exec </dev/null
rm -f $D/log.txt
hz=100
t0=\$(cut -d' ' -f1 /proc/uptime)
luna-send -n 1 palm://com.palm.applicationManager/launch '{"id":"com.youtube.touchpad"}' >/dev/null
pid=
for i in \$(seq 1 100); do
  for p in /proc/[0-9]*; do case "\$(readlink \$p/exe 2>/dev/null)" in *com.youtube.touchpad*) pid=\${p#/proc/};; esac; done
  [ -n "\$pid" ] && break; sleep 0.1
done
[ -n "\$pid" ] || { echo "no process"; exit 1; }
st=\$(cut -d' ' -f22 /proc/\$pid/stat)
echo "launch requested at uptime \$t0 s; process \$pid started at \$(echo \$st | awk '{printf "%.2f", \$1/100}') s"
echo "pre-main: \$(echo "\$t0 \$st" | awk '{printf "%.2f", \$2/100-\$1}') s"
sleep $wait
INNER
sh /tmp/yt-measure.sh; rm -f /tmp/yt-measure.sh
SCRIPT
timeout 60 "$N" -d "$DEVICE" get "file://$D/log.txt" | tr -d '\r' > "$here/app/logs/$name.log"
echo "log: app/logs/$name.log"
grep -E "fully drawn|first frame presented|Start returned|dispatching Start|loader: .*libcobalt|latency:" "$here/app/logs/$name.log" | head -20
