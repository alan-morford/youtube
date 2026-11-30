#!/usr/bin/env bash
# Plays videos as a guest on a TouchPad running the app with debug=1, and
# reports, per video, whether a player was created and whether DRM was asked for.
#   tools/guest-run.sh VIDEO_ID [VIDEO_ID...]
#   tools/guest-run.sh -f script.txt      # run a raw inject script instead
# Env: DEVICE=<nduid> (novacom -l), NOVACOM=<path to novacom> (default: the
# Windows SDK novacom.exe used by run-spike.sh if present, else novacom on PATH), WAIT=55 (s per video).
# Frames land in app/logs/guest-<n>.ppm (gitignored), the log excerpt on stdout.
#
# How it drives the app: a deep link ("link https://www.youtube.com/tv?v=ID")
# reloads YouTube onto its account picker. With no accounts on the device
# "Add account" is focused; with accounts, the first account, whose gear
# (one DOWN) opens "Use account / Remove account". "Watch as guest" is the
# bottom row and further DOWNs stay on it, so DOWN x3 then RETURN picks it in
# both cases; YouTube then opens the linked video (after any ads). Taps don't
# work on the picker; keys do.
# inject.txt is written to /tmp and moved into place, because the app polls
# for it every second and would otherwise read a half-written (empty) file.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
if [ -z "${NOVACOM:-}" ]; then
  # WSL: the device is on Windows' USB, so Windows' novacom.exe reaches it
  # (a Linux novacom inside WSL can't), the same default as run-spike.sh.
  win="/mnt/c/Program Files (x86)/HP webOS/SDK/bin/novacom.exe"
  if [ -x "$win" ]; then NOVACOM=$win; else NOVACOM=$(command -v novacom || echo novacom); fi
fi
if [ -z "${DEVICE:-}" ]; then
  DEVICE=$("$NOVACOM" -l 2>/dev/null | tr -d '\r' | awk 'NF>=2{print $2}')
  [ "$(printf '%s\n' "$DEVICE" | grep -c .)" -eq 1 ] || { echo "set DEVICE=<nduid>: attached: ${DEVICE:-none}" >&2; exit 1; }
fi
A=/media/cryptofs/apps/usr/palm/applications/com.youtube.touchpad
nc() { "$NOVACOM" -d "$DEVICE" "$@"; }
dev_sh() { nc run file:///bin/sh | tr -d '\r'; }

script=$(mktemp)
trap 'rm -f "$script"' EXIT
if [ "${1:-}" = -f ]; then
  cp "$2" "$script"
else
  [ $# -gt 0 ] || { echo "usage: $0 VIDEO_ID... | -f script.txt" >&2; exit 1; }
  for v in "$@"; do
    printf 'link https://www.youtube.com/tv?v=%s\nwait 7000\nkey DOWN\nwait 800\nkey DOWN\nwait 800\nkey DOWN\nwait 1500\nkey RETURN\nwait %d\ngrab\n' \
      "$v" "$(( ${WAIT:-55} * 1000 ))" >> "$script"
  done
fi
grabs=$(grep -c '^grab' "$script" || true)
# poll limit (2 s steps): the script's own waits plus 30 s slack per grab
total_ms=$(awk '$1=="wait"{s+=$2} END{print s+0}' "$script")
polls=$(( (total_ms / 1000 + 30 * (grabs + 1)) / 2 ))

[ "$(echo 'pidof vitayt >/dev/null && echo up' | dev_sh)" = up ] ||
  { echo "app not running: tools/run-spike.sh launch app (with NOVACOM/DEVICE set), then retry" >&2; exit 1; }
dev_sh <<EOF >/dev/null
[ -f $A/data/config.txt ] && grep -q '^debug=1' $A/data/config.txt || echo debug=1 >> $A/data/config.txt
rm -f $A/data/frame-*.ppm; wc -l < $A/data/log.txt > /tmp/guest-run.mark
EOF
nc put file:///tmp/guest-run.inject < "$script"
dev_sh <<EOF | grep -v 'gl: \|status:\|net: \|egl: [0-9]\|uncompiled_js'
mv /tmp/guest-run.inject $A/data/inject.txt
for i in \$(seq 1 $polls); do
  [ \$(ls $A/data/frame-*.ppm 2>/dev/null | wc -l) -ge $grabs ] && break
  pidof vitayt >/dev/null || { echo "!! app exited during the run"; break; }
  sleep 2
done; sleep 2
[ -f $A/data/inject.txt ] && { echo "!! inject.txt never picked up (debug=1 set before launch?)"; rm -f $A/data/inject.txt; }
tail -n +\$(cat /tmp/guest-run.mark) $A/data/log.txt
EOF
mkdir -p "$here/app/logs"
i=0
for f in $(echo "ls $A/data | grep '^frame-' | sort -t- -k2 -n" | dev_sh); do
  i=$((i + 1)); nc get "file://$A/data/$f" > "$here/app/logs/guest-$i.ppm"
done
echo "== $i frame(s) in app/logs/guest-*.ppm"
