#!/usr/bin/env bash
# Runs an inject script in the running app: copies <file> to
# /media/cryptofs/apps/usr/palm/applications/com.youtube.touchpad/data/inject.txt (the app reads and deletes it, see input.cc).
#   tools/app-inject.sh <script file>
set -euo pipefail
N="/mnt/c/Program Files (x86)/HP webOS/SDK/bin/novacom.exe"
timeout 60 "$N" -d "${DEVICE:?set DEVICE=<nduid> (novacom -l)}" put file:///media/cryptofs/apps/usr/palm/applications/com.youtube.touchpad/data/inject.txt < "$1"
