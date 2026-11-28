#!/usr/bin/env bash
# Read-only survey of the connected TouchPad: OS build, memory, GPU/media
# libraries, and whether the spike prerequisites (nizovn glibc + qt5sdk jailer)
# are installed. Changes nothing on the device.
#
# The TouchPad is on Windows' USB; this uses the Windows SDK's novacom.exe
# with the script on stdin, as the sibling projects do (../../novacom.md).
set -uo pipefail
NOVACOM=${NOVACOM:-"/mnt/c/Program Files (x86)/HP webOS/SDK/bin/novacom.exe"}
# Always address the TouchPad by its nduid: other webOS devices (e.g. a Pre 3,
# "mantaray") may be on USB at the same time, and plain novacom picks the first.
# Device: DEVICE=<nduid> (see `novacom -l`); with one device attached it is found automatically.
if [ -z "${DEVICE:-}" ]; then
  DEVICE=$("/mnt/c/Program Files (x86)/HP webOS/SDK/bin/novacom.exe" -l 2>/dev/null | tr -d '\r' | awk 'NF>=2{print $2}')
  [ "$(printf '%s\n' "$DEVICE" | grep -c .)" -eq 1 ] || { echo "set DEVICE=<nduid>: attached devices: ${DEVICE:-none}" >&2; exit 1; }
fi
novacom() { "$NOVACOM" -d "$DEVICE" "$@"; }

if ! novacom -l 2>/dev/null | grep -q .; then
  echo "No webOS device visible to novacom (novacom -l is empty)."
  echo "Check the TouchPad is plugged in, unlocked, and not in USB drive mode."
  exit 1
fi
novacom -l

# The script goes over stdin: Windows novacom.exe mangles multi-line arguments.
novacom run file:///bin/sh <<'DEVICE_SCRIPT' | tr -d '\r'
A=/media/cryptofs/apps/usr/palm/applications
echo "== build";     cat /etc/palm-build-info 2>/dev/null
echo "== kernel";    uname -a
echo "== cpu";       grep -E "Processor|Features|Hardware" /proc/cpuinfo
echo "== cpufreq";   cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_available_frequencies /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null
echo "== memory";    grep -E "MemTotal|MemFree|Cached|SwapTotal|SwapFree" /proc/meminfo
echo "== storage";   df -h /media/internal /media/cryptofs 2>/dev/null
echo "== libc";      ls -l /lib/libc-* /lib/ld-* 2>/dev/null
echo "== gpu/media libs"
for l in libEGL.so libGLESv2.so libSDL-1.2.so.0 libpdl.so libasound.so.2 libpulse.so.0 libpulse-simple.so.0 \
         libOmxCore.so libOmxVdec.so libOmxH264Dec.so libgstreamer-0.10.so.0 libgstomx.so; do
  f=$(ls /usr/lib/$l /lib/$l /usr/lib/gstreamer-0.10/$l 2>/dev/null | head -1)
  printf "  %-26s %s\n" "$l" "${f:-missing}"
done
echo "== spike prerequisites"
for p in com.nizovn.glibc com.nizovn.qt5sdk com.nizovn.qt5 com.nizovn.qt5qpaplugins com.nizovn.openssl com.nizovn.cacert; do
  printf "  %-26s %s\n" "$p" "$( [ -d $A/$p ] && echo installed || echo MISSING)"
done
printf "  %-26s %s\n" "/usr/bin/jailer wrapper" "$(grep -q qt5sdk /usr/bin/jailer 2>/dev/null && echo "present (nizovn)" || echo "stock")"
printf "  %-26s %s\n" "/etc/jail_qt5.conf" "$( [ -f /etc/jail_qt5.conf ] && echo present || echo MISSING)"
echo "== installed spikes"; ls -d $A/org.vitayt.spike.* 2>/dev/null || echo "  (none)"
echo "== spike logs";       ls -l /media/internal/ytspike-*.log 2>/dev/null || echo "  (none)"
DEVICE_SCRIPT
