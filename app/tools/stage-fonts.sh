#!/usr/bin/env bash
# Stages Cobalt's official "limited" system font package for the TouchPad:
# the Evergreen .crx ships an empty fonts.xml, so the platform must supply
# fonts through kSbSystemPathFontDirectory. Uses upstream's own
# starboard/content/fonts/scripts/filter_fonts.py with the category values of
# its 'limited' profile (same choice as the PS Vita port), so the result is the
# package a Starboard build would produce.
#   stage-fonts.sh <cobalt sparse checkout> <out dir>
set -euo pipefail
SRC=${1:?cobalt checkout}/starboard/content/fonts
OUT=${2:?out dir}
LIMITED=(sans-serif=2 serif=0 fcc-captions=0 fallback-lang-non-cjk=1 fallback-lang-cjk=0
         fallback-lang-cjk-low-quality=1 fallback-historic=0 fallback-color-emoji=0
         fallback-emoji=1 fallback-symbols=1)
rm -rf "$OUT"
mkdir -p "$OUT"
python3 -I "$SRC/scripts/filter_fonts.py" -i "$SRC/config/common/fonts.xml" -o "$OUT/fonts.xml" "${LIMITED[@]}"
python3 -I "$SRC/scripts/filter_fonts.py" -i "$SRC/config/common/fonts.xml" -f "$SRC/font_files" "${LIMITED[@]}" |
  while read -r f; do [ -n "$f" ] && cp "$f" "$OUT/"; done
cp "$SRC/LICENSES.txt" "$OUT/"
echo "fonts: $(ls "$OUT" | wc -l) files, $(du -sh "$OUT" | cut -f1) -> $OUT"
