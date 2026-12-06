#!/bin/sh
# Puts back an earlier XFADE version saved by install.sh (or by hand) in ~/Documents/XFADE Releases.
# Use it when a newer build misbehaves in Live: the device and its externals return exactly as they were.
#   tools/m4l/rollback.sh            lists the saved versions
#   tools/m4l/rollback.sh beta1      reinstalls "beta1"
# Then reopen Live. Sets saved with a newer device keep working where the older device has the same
# controls; controls the older device doesn't have are ignored.
set -eu
releases="$HOME/Documents/XFADE Releases"
if [ $# -eq 0 ]; then
  echo "Saved XFADE versions (newest first):"
  ls -t "$releases" 2>/dev/null | while read -r r; do
    printf "  %-24s %s\n" "$r" "$(grep -h saved= "$releases/$r/RELEASE.txt" 2>/dev/null | cut -d= -f2)"
  done
  echo "Usage: $0 <version>"
  exit 0
fi
rel="$releases/$1"
[ -f "$rel/XFADE.amxd" ] || { echo "no saved version '$1' in $releases" >&2; exit 1; }
if pgrep -xq "Live" || pgrep -fq "Ableton Live" || pgrep -xq "Max"; then
  echo "Ableton Live or Max is running: save your set, quit both, then run this again." >&2
  exit 1
fi
for max in "Max 8" "Max 9"; do
  [ -d "$rel/$max/XFADE" ] || continue
  dir="$HOME/Documents/$max/Packages"
  mkdir -p "$dir"
  rm -rf "$dir/XFADE"
  cp -R "$rel/$max/XFADE" "$dir/XFADE"
  for mxo in "$dir"/XFADE/externals/*.mxo; do
    codesign --verify "$mxo" || { echo "$mxo signature invalid" >&2; exit 1; }
  done
  echo "restored $dir/XFADE"
done
devices="$HOME/Music/Ableton/User Library/Presets/Audio Effects/Max Audio Effect/XFADE"
mkdir -p "$devices"
cp "$rel/XFADE.amxd" "$devices/"
xattr -wx com.apple.FinderInfo "616D7864612D6C76$(printf "%048d" 0)" "$devices/XFADE.amxd"
echo "XFADE is now version '$1' ($(grep -h git= "$rel/RELEASE.txt" 2>/dev/null | cut -d= -f2)). Reopen Live."
