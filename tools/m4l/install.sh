#!/bin/sh
# Installs XFADE for Ableton Live on this Mac (Sprint 5):
#   1. copies the built Max package (xfade~ and the xfade.latent display, both signed) into the Max 8 and
#      Max 9 package folders, so Live's Max finds them whichever Max version it uses;
#   2. builds the XFADE device and copies it into Live's User Library
#      (Browser: User Library > Presets > Audio Effects > Max Audio Effect > XFADE).
#   3. saves a copy of what it installed in ~/Documents/XFADE Releases/<label>, so any earlier version
#      can be put back with tools/m4l/rollback.sh <label> (label: $2, else the git description).
# Run after building: cmake --build build-rel --target xfade_tilde xfade_latent
# Usage: tools/m4l/install.sh [build dir] [label]
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
build=${1:-"$root/build-rel"}
label=${2:-$(git -C "$root" describe --tags --always --dirty 2>/dev/null || echo unlabelled)}
package="$build/max/XFADE"
releases="$HOME/Documents/XFADE Releases"

# Replacing externals under a running Max can crash it and lose the open set: quit Live and Max first.
if pgrep -xq "Live" || pgrep -fq "Ableton Live" || pgrep -xq "Max"; then
  echo "Ableton Live or Max is running: save your set, quit both, then run this again." >&2
  exit 1
fi

for ext in "xfade~" "xfade.latent"; do  # rerun this script after every rebuild
  if [ ! -d "$package/externals/$ext.mxo" ]; then
    echo "$ext.mxo not found in $package/externals — build it first (targets xfade_tilde xfade_latent)" >&2
    exit 1
  fi
done
cat > "$package/package-info.json" <<'EOF'
{ "name": "XFADE", "version": "0.5.0", "description": "XFADE transition instrument (xfade~, xfade.latent)" }
EOF

for max in "Max 8" "Max 9"; do
  dir="$HOME/Documents/$max/Packages"
  [ -d "$HOME/Documents/$max" ] || continue
  mkdir -p "$dir"
  # A real copy, not a link: Max's package scan is not reliable through symlinks.
  rm -rf "$dir/XFADE"
  cp -R "$package" "$dir/XFADE"
  for ext in "xfade~" "xfade.latent"; do
    codesign --verify "$dir/XFADE/externals/$ext.mxo" || { echo "$ext.mxo signature invalid: rebuild" >&2; exit 1; }
  done
  echo "installed $dir/XFADE"
done

devices="$HOME/Music/Ableton/User Library/Presets/Audio Effects/Max Audio Effect/XFADE"
mkdir -p "$devices"
python3 "$root/tools/m4l/build_devices.py" "$build/max/devices"
rm -f "$devices/XFADE Send.amxd"   # no longer used: B arrives through Live's mixer
for d in "XFADE.amxd"; do
  cp "$build/max/devices/$d" "$devices/"
  # Finder type/creator as Live sets them on its own devices ('amxd' / 'a-lv').
  xattr -wx com.apple.FinderInfo "616D7864612D6C76$(printf "%048d" 0)" "$devices/$d"
done
echo "devices in: $devices"

# Keep this version, so it can be put back later (tools/m4l/rollback.sh).
rel="$releases/$label"
rm -rf "$rel"
for max in "Max 8" "Max 9"; do
  [ -d "$HOME/Documents/$max/Packages/XFADE" ] || continue
  mkdir -p "$rel/$max"
  cp -R "$HOME/Documents/$max/Packages/XFADE" "$rel/$max/"
done
cp "$devices/XFADE.amxd" "$rel/"
printf "label=%s\ngit=%s\nsaved=%s\n" "$label" "$(git -C "$root" rev-parse --short HEAD 2>/dev/null || echo unknown)" \
  "$(date '+%Y-%m-%d %H:%M')" > "$rel/RELEASE.txt"
echo "saved as release '$label' in: $rel"
