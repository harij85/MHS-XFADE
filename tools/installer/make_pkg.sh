#!/bin/sh
# Builds the XFADE beta installer: dist/XFADE-<version>.pkg, a standard macOS installer a new user
# double-clicks. No Terminal, no build tools, no source code needed on their Mac.
#
#   tools/installer/make_pkg.sh [build dir] [version]       (defaults: build-rel, git description)
#
# What goes in: the Max package (xfade~ and xfade.latent), the XFADE device, the User Manual (as an
# HTML page, from docs/USER_MANUAL.md) and the rollback and uninstall scripts. Everything is staged in /Library/Application Support/XFADE/<version>; the
# postinstall script then copies it into the logged-in user's Max package folders and Live User
# Library (both live in the user's home, which a .pkg payload cannot target), exactly as install.sh does,
# and saves the version in ~/Documents/XFADE Releases so rollback works the same way.
#
# Signing: the externals are re-signed with the Developer ID Application identity (hardened runtime,
# secure timestamp) and the package with Developer ID Installer. If NOTARY_PROFILE names a notarytool
# keychain profile (xcrun notarytool store-credentials), the package is also notarised and stapled, so
# Gatekeeper opens it without a warning. Override identities with SIGN_APP / SIGN_PKG.
# Contains no audio and nothing derived from it.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
build=${1:-"$root/build-rel"}
version=${2:-$(git -C "$root" describe --tags --always --dirty 2>/dev/null | sed 's/^xfade-//')}
here="$root/tools/installer"
dist="$root/dist"
sign_app=${SIGN_APP:-$(security find-identity -v -p codesigning | sed -n 's/.*"\(Developer ID Application:[^"]*\)".*/\1/p' | head -1)}
sign_pkg=${SIGN_PKG:-$(security find-identity -v | sed -n 's/.*"\(Developer ID Installer:[^"]*\)".*/\1/p' | head -1)}
[ -n "$sign_app" ] && [ -n "$sign_pkg" ] || { echo "Developer ID Application/Installer identities not found" >&2; exit 1; }

for ext in "xfade~" "xfade.latent"; do
  [ -d "$build/max/XFADE/externals/$ext.mxo" ] || { echo "$ext.mxo missing: cmake --build $build --target xfade_tilde xfade_latent" >&2; exit 1; }
done

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
payload="$stage/payload/$version"
mkdir -p "$payload"

# 1. The Max package, re-signed for distribution.
cp -R "$build/max/XFADE" "$payload/XFADE"
cat > "$payload/XFADE/package-info.json" <<EOF
{ "name": "XFADE", "version": "$version", "description": "XFADE transition instrument (xfade~, xfade.latent)" }
EOF
for mxo in "$payload"/XFADE/externals/*.mxo; do
  codesign --force --options runtime --timestamp --sign "$sign_app" "$mxo"
  codesign --verify --strict "$mxo"
done

# 2. The device, built fresh from the same commit.
python3 "$root/tools/m4l/build_devices.py" "$stage/devices" >/dev/null
cp "$stage/devices/XFADE.amxd" "$payload/"

# 3. Helpers the user keeps: going back to an earlier version, and removing XFADE.
cp "$root/tools/m4l/rollback.sh" "$payload/rollback.sh"
cp "$here/uninstall.sh" "$payload/uninstall.sh"
chmod 755 "$payload"/*.sh
python3 "$here/md_to_html.py" "$root/docs/USER_MANUAL.md" "$payload/XFADE User Manual.html" "XFADE $version User Manual"
printf "label=%s\ngit=%s\nsaved=%s\n" "$version" "$(git -C "$root" rev-parse --short HEAD)" "$(date '+%Y-%m-%d %H:%M')" \
  > "$payload/RELEASE.txt"

# 4. Scripts know which version they install.
mkdir -p "$stage/scripts"
for s in preinstall postinstall; do
  sed "s/@VERSION@/$version/g" "$here/scripts/$s" > "$stage/scripts/$s"
  chmod 755 "$stage/scripts/$s"
done

mkdir -p "$dist"
pkgbuild --root "$stage/payload" --install-location "/Library/Application Support/XFADE" \
  --scripts "$stage/scripts" --identifier com.harij85.xfade --version "$version" "$stage/xfade.pkg" >/dev/null
sed "s/@VERSION@/$version/g" "$here/distribution.xml" > "$stage/distribution.xml"
mkdir -p "$stage/resources"
for r in "$here"/resources/*; do sed "s/@VERSION@/$version/g" "$r" > "$stage/resources/$(basename "$r")"; done
out="$dist/XFADE-$version.pkg"
productbuild --distribution "$stage/distribution.xml" --resources "$stage/resources" --package-path "$stage" \
  --sign "$sign_pkg" --timestamp "$out" >/dev/null
pkgutil --check-signature "$out" | sed -n '1,3p'

if [ -n "${NOTARY_PROFILE:-}" ]; then
  xcrun notarytool submit "$out" --keychain-profile "$NOTARY_PROFILE" --wait
  xcrun stapler staple "$out"
else
  echo "not notarised (set NOTARY_PROFILE): users open it with right-click > Open the first time"
fi
echo "installer: $out"
