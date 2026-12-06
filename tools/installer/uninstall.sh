#!/bin/sh
# Removes XFADE from this user's Max and Live folders. Saved versions in ~/Documents/XFADE Releases are
# kept (delete that folder by hand to remove them too); your Live sets are never touched.
set -eu
if pgrep -xq "Live" || pgrep -fq "Ableton Live" || pgrep -xq "Max"; then
  echo "Ableton Live or Max is running: save your set, quit both, then run this again." >&2
  exit 1
fi
for max in "Max 8" "Max 9"; do rm -rf "$HOME/Documents/$max/Packages/XFADE"; done
rm -rf "$HOME/Music/Ableton/User Library/Presets/Audio Effects/Max Audio Effect/XFADE"
echo "XFADE removed. Saved versions are still in ~/Documents/XFADE Releases."
