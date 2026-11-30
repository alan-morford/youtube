#!/bin/sh
# Why did a video fail? Reads an app log (debug=1 in data/config.txt) and says
# whether YouTube asked for DRM, or only offered formats our limits refused.
#   tools/run-spike.sh log app     # -> app/logs/log.txt
#   tools/guest-verdict.sh [app/logs/log.txt]
# Run it once for a failing video as guest and once signed in, same video,
# fresh launch each time (format queries are logged once per launch).
log=${1:-app/logs/log.txt}
[ -r "$log" ] || { echo "no log at $log"; exit 1; }

drm_q=$(grep -c "media: can play .* key_system='[^']" "$log")
drm_sys=$(grep -c 'SbDrmCreateSystem(' "$log")
drm_player=$(grep -c 'player: refused: needs DRM' "$log")
created=$(grep -c 'player: create ' "$log")
refused=$(grep "media: can play .* key_system=''? no" "$log" | grep 'video/')

echo "key-system queries:        $drm_q"
grep -o "key_system='[^']\+'" "$log" | sort | uniq -c | sed 's/^/    /'
echo "SbDrmCreateSystem calls:   $drm_sys"
echo "players refused for DRM:   $drm_player"
echo "players created:           $created"
echo "plain video formats refused: $(printf '%s' "$refused" | grep -c .)"
printf '%s\n' "$refused" | sed -n 's/.*can play .\(.*\). key_system.*/    \1/p' | sort -u | head -20
echo
if [ "$drm_sys" -gt 0 ] || [ "$drm_player" -gt 0 ]; then
  echo "VERDICT: DRM. YouTube sent this session an encrypted stream."
elif [ "$created" -eq 0 ] && [ -n "$refused" ]; then
  echo "VERDICT: FORMAT LIMITS. No DRM was asked for; every plain format offered was refused (list above)."
elif [ "$created" -gt 0 ] && ! grep -q 'player: error' "$log"; then
  echo "VERDICT: PLAYED. No DRM; $created player(s) created, no player errors."
else
  echo "VERDICT: inconclusive (no DRM, player created). Check 'player: error' lines:"
  grep 'player: error' "$log" | tail -5 | sed 's/^/    /'
fi
