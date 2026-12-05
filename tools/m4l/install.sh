#!/bin/sh
# Installs XFADE for Ableton Live on this Mac (Sprint 5):
#   1. copies the built Max package (xfade~ external, signed) into the Max 8 and Max 9 package folders,
#      so Live's Max finds xfade~ whichever Max version it uses;
#   2. builds the XFADE device and copies it into Live's User Library
#      (Browser: User Library > Presets > Audio Effects > Max Audio Effect > XFADE).
# Run after building: cmake --build build-rel --target xfade_tilde
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
build=${1:-"$root/build-rel"}
package="$build/max/XFADE"

if [ ! -d "$package/externals/xfade~.mxo" ]; then  # rerun this script after every rebuild
  echo "xfade~.mxo not found in $package/externals — build it first (target xfade_tilde)" >&2
  exit 1
fi
cat > "$package/package-info.json" <<'EOF'
{ "name": "XFADE", "version": "0.5.0", "description": "XFADE transition instrument (xfade~)" }
EOF

for max in "Max 8" "Max 9"; do
  dir="$HOME/Documents/$max/Packages"
  [ -d "$HOME/Documents/$max" ] || continue
  mkdir -p "$dir"
  # A real copy, not a link: Max's package scan is not reliable through symlinks.
  rm -rf "$dir/XFADE"
  cp -R "$package" "$dir/XFADE"
  codesign --verify "$dir/XFADE/externals/xfade~.mxo" || { echo "xfade~.mxo signature invalid: rebuild" >&2; exit 1; }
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
