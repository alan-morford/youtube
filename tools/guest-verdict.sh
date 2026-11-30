#!/bin/sh
# Why did a video fail? Reads an app log (debug=1 in data/config.txt) and says
# whether YouTube asked for DRM, or only offered formats our limits refused.
#   tools/guest-verdict.sh [log]        (default app/logs/log.txt)
# Best fed one video's excerpt: tools/guest-run.sh prints the log lines of its
# own run, so `tools/guest-run.sh ID > run.txt; tools/guest-verdict.sh run.txt`.
# A whole-session log mixes every video (and ads) watched since launch.
# Key-system queries are logged every time, other format queries once per distinct string per launch: for a clean
# FORMAT LIMITS verdict, close and relaunch the app first.
log=${1:-app/logs/log.txt}
[ -r "$log" ] || { echo "no log at $log"; exit 1; }

count() { grep -c "$1" "$log"; }
drm_q=$(count "media: can play .* key_system='[^']")
drm_sys=$(count 'SbDrmCreateSystem(')
# YouTube asking the video's own H.264 with a key system = it has only
# encrypted formats for this session (its start-up probes are VP9 only).
drm_h264=$(grep "media: can play 'video/mp4; codecs=\"avc[13][^']*' key_system='[^']" "$log" | grep -c .)
notice=$(count 'media: video offered only with DRM')
# ...and no player after the last such question (earlier ads may have played)
last_ask=$(grep -n "media: can play 'video/mp4; codecs=\"avc[13][^']*' key_system='[^']" "$log" | tail -1 | cut -d: -f1)
last_player=$(grep -n 'player: create ' "$log" | tail -1 | cut -d: -f1)
created=$(count 'player: create ')
drm_player=$(grep 'player: create ' "$log" | grep -vc 'drm=(nil)')
punch=$(grep 'player: create ' "$log" | grep 'drm=(nil)' | grep -vc 'mode=0')
refused=$(count 'player: refused: ')
opened=$((created - refused))
errors=$(count 'player: error')
fmt_no=$(grep "media: can play .* key_system=''? no" "$log" | grep 'video/')

echo "key-system queries:          $drm_q (YouTube probes these every session: not DRM by itself)"
echo "H.264 asked with key system: $drm_h264 (YouTube had only encrypted formats)"
echo "SbDrmCreateSystem calls:     $drm_sys"
echo "DRM notice shown:            $notice"
echo "players created:             $created (with DRM: $drm_player, punch-out: $punch)"
echo "players refused:             $refused"
grep -o 'player: refused: .*' "$log" | sort | uniq -c | sed 's/^/    /'
echo "player errors:               $errors"
avc_no=$(printf '%s\n' "$fmt_no" | grep 'avc[13]')
echo "plain video formats refused: $(printf '%s' "$fmt_no" | grep -c .) (H.264 ones: $(printf '%s' "$avc_no" | grep -c .); AV1/VP9 are never accepted)"
printf '%s\n' "$avc_no" | sed -n 's/.*can play .\(.*\). key_system.*/    \1/p' | sort -u | head -20
echo
if [ "$drm_sys" -gt 0 ] || [ "$drm_player" -gt 0 ]; then
  echo "VERDICT: DRM. YouTube sent this session an encrypted stream."
elif [ "$drm_h264" -gt 0 ] && [ "${last_player:-0}" -lt "$last_ask" ]; then
  echo "VERDICT: DRM ONLY. YouTube offered this video only encrypted (asked H.264 with a key system, no player)."
elif [ "$punch" -gt 0 ]; then
  echo "VERDICT: PUNCH-OUT. YouTube asked for a punch-out player (no DRM); we only do decode-to-texture."
elif [ "$created" -eq 0 ] && [ -n "$fmt_no" ]; then
  echo "VERDICT: FORMAT LIMITS. No DRM and no player: YouTube found no format we accept (refused list above)."
elif [ "$created" -eq 0 ]; then
  echo "VERDICT: NO PLAYER. No DRM, no format refused, no player created: the failure is before playback."
elif [ "$refused" -gt 0 ] || [ "$errors" -gt 0 ]; then
  echo "VERDICT: PLAYER FAILED. No DRM; a player was refused or reported an error:"
  grep 'player: refused: \|player: error' "$log" | tail -5 | sed 's/^/    /'
else
  echo "VERDICT: PLAYED. No DRM; $opened player(s) opened, no player errors."
fi
