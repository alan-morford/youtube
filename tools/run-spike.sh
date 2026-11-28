#!/usr/bin/env bash
# Device steps for the feasibility spikes, using the same workflow as the
# sibling webOS projects (see ../../mlbatbat/CLAUDE.md, ../../novacom.md):
#  * the TouchPad is on Windows' USB, reached with the Windows SDK's novacom.exe,
#    shell scripts sent on stdin;
#  * webOS CE rejects the HP SDK's palm-install, so packages go in with
#    novacom put + appinstaller/installNoVerify, run from a script file with
#    exec </dev/null (luna-send eats stdin);
#  * one novacom session at a time, nothing left running between steps.
#
#   tools/run-spike.sh install <name>   # s1 s2 s2sys s3 s4 s5m256 s5m512 s5m256sys s5m512sys, or "app"
#   tools/run-spike.sh launch  <name>   # starts it through the application manager (inside the PDK jail)
#   tools/run-spike.sh log     <name>   # copies /media/internal/ytspike-<name>.log to spikes/results/
#   tools/run-spike.sh remove  <name>
#   tools/run-spike.sh close   <name>   # close a running instance (do this before remove/install)
set -euo pipefail
NOVACOM=${NOVACOM:-"/mnt/c/Program Files (x86)/HP webOS/SDK/bin/novacom.exe"}
# Always address the TouchPad by its nduid: other webOS devices (e.g. a Pre 3,
# "mantaray") may be on USB at the same time, and plain novacom picks the first.
# Device: DEVICE=<nduid> (see `novacom -l`); with one device attached it is found automatically.
if [ -z "${DEVICE:-}" ]; then
  DEVICE=$("/mnt/c/Program Files (x86)/HP webOS/SDK/bin/novacom.exe" -l 2>/dev/null | tr -d '\r' | awk 'NF>=2{print $2}')
  [ "$(printf '%s\n' "$DEVICE" | grep -c .)" -eq 1 ] || { echo "set DEVICE=<nduid>: attached devices: ${DEVICE:-none}" >&2; exit 1; }
fi
nc() { "$NOVACOM" -d "$DEVICE" "$@"; }
dev_sh() { nc run file:///bin/sh | tr -d '\r'; }   # script on stdin

cmd=${1:?usage: run-spike.sh install|launch|log|remove <name>}
name=${2:?spike name, e.g. s1}
WORK=${WORK:-$HOME/webos-yt-work}
here=$(cd "$(dirname "$0")/.." && pwd)
app=org.vitayt.spike.$name
devlog=/media/internal/ytspike-$name.log
if [ "$name" = app ]; then  # the real app (app/): its log lives in its data dir
  app=com.youtube.touchpad
  devlog=/media/cryptofs/apps/usr/palm/applications/com.youtube.touchpad/data/log.txt
fi

luna() { # writes the luna-send lines to a device script and runs it with stdin closed
  dev_sh <<EOF
cat > /tmp/ytspike-$cmd.sh <<'SCRIPT'
exec </dev/null
$1
SCRIPT
sh /tmp/ytspike-$cmd.sh; rm -f /tmp/ytspike-$cmd.sh
EOF
}

case $cmd in
  install)
    ipk=$(ls -t "$WORK/out/${app}"_*.ipk 2>/dev/null | head -1)
    [ -n "$ipk" ] || { echo "no ipk for $app in $WORK/out (run spikes/build-all.sh)"; exit 1; }
    target=/media/internal/.developer/$(basename "$ipk")
    echo 'mkdir -p /media/internal/.developer' | dev_sh
    echo "put $(basename "$ipk")"
    nc put "file://$target" < "$ipk"
    luna "luna-send -n 6 palm://com.palm.appinstaller/installNoVerify '{\"subscribe\":true,\"target\":\"$target\",\"uncompressedSize\":0}'"
    echo 'ls -d /media/cryptofs/apps/usr/palm/applications/'"$app"' 2>/dev/null && echo INSTALLED || echo NOT-INSTALLED' | dev_sh
    ;;
  remove)
    # one reply, no subscription: an uninstall sends fewer status messages
    # than an install, and luna-send -n would wait for them forever
    luna "luna-send -n 1 palm://com.palm.appinstaller/remove '{\"packageName\":\"$app\"}'"
    echo 'sleep 3; ls -d /media/cryptofs/apps/usr/palm/applications/'"$app"' 2>/dev/null && echo STILL-INSTALLED || echo REMOVED' | dev_sh
    ;;
  close)
    # Close a running instance and wait for it to exit. Removing or
    # reinstalling an app while it runs leaves its jail's mounts behind, and
    # the next launch then fails ("too many failures.. giving up!").
    bin=$( [ "$name" = app ] && echo vitayt || echo "ytspike-$name" )
    # (webOS 3's applicationManager has no closeByAppId: SIGTERM, which the
    # app handles as "quit", then SIGKILL if it doesn't go)
    luna "pidof $bin >/dev/null && kill \$(pidof $bin)
for i in 1 2 3 4 5 6 7 8 9 10; do pidof $bin >/dev/null || break; sleep 1; done
pidof $bin >/dev/null && { echo 'still running: kill -9'; kill -9 \$(pidof $bin); sleep 2; }
pidof $bin >/dev/null && echo STILL-RUNNING || echo CLOSED"
    ;;
  launch)
    # remove the last run's log first so the next 'log' only shows this run
    luna "rm -f $devlog
luna-send -n 1 palm://com.palm.applicationManager/launch '{\"id\":\"$app\"}'"
    ;;
  log)
    mkdir -p "$here/spikes/results"
    out="$here/spikes/results/ytspike-$name.log"
    [ "$name" = app ] && out="$here/app/logs/log.txt" && mkdir -p "$here/app/logs"
    nc get "file://$devlog" | tr -d '\r' > "$out"
    echo "saved $out"
    if [ "$name" = app ]; then tail -40 "$out"; exit 0; fi
    grep -E '^RESULT|summary.failures|^CRASH' "$out" || echo "(no RESULT lines yet: still running, or it did not start; see /var/log/messages)"
    ;;
  *) echo "unknown command $cmd"; exit 1 ;;
esac
