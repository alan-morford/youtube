#!/usr/bin/env bash
# One development cycle for the vitayt app: rebuild, remove + reinstall,
# launch, wait, pull the log. Each device step is its own novacom session.
#   tools/app-cycle.sh [seconds to wait before pulling the log, default 40]
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
source ~/webos-yt-work/env.sh
make -s -C "$here/app" ipk >/dev/null
# every device step has a hard time limit, so a stuck luna-send can't hang the cycle
rs() { timeout "$1" "$here/tools/run-spike.sh" "${@:2}"; }
rs 60 close app | tail -1
rs 60 remove app >/dev/null || true
rs 240 install app | tail -1
rs 60 launch app >/dev/null
sleep "${1:-40}"
rs 60 log app >/dev/null
echo "log: $here/app/logs/log.txt ($(wc -l < "$here/app/logs/log.txt") lines)"
