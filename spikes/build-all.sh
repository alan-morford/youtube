#!/usr/bin/env bash
# Builds every spike .ipk into ~/webos-yt-work/out.
# Prereq (once): ../toolchain/setup.sh
set -euo pipefail
cd "$(dirname "$0")"
source "${WORK:-$HOME/webos-yt-work}/env.sh"

build() { # dir [make args...]
  local d=$1; shift
  echo "== $d $*"
  make -C "$d" ipk "$@" 2>&1 | grep -E 'error|ERROR|newest glibc|\.ipk$' || true
  test "${PIPESTATUS[0]}" -eq 0
}

build s1-hello-jail
build s2-gles2-context
build s2-gles2-context GLIBC_MODE=system      # GLES2 test without nizovn's glibc
build s3-evergreen-load
build s4-decode-bench
for m in 256 512; do
  build s5-memory REQ_MEM=$m
  build s5-memory REQ_MEM=$m GLIBC_MODE=system
done
echo
ls -la "$WORK/out"
