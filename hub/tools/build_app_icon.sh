#!/bin/sh
set -eu

workspace=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd -P)
source="$workspace/hub/assets/tye-app-icon-v4-transparent-keyline-1024.png"
destination="$workspace/TYE Hub.app/Contents/Resources/TYEHub.icns"
temporary=$(mktemp -d "${TMPDIR:-/tmp}/tye-hub-icon.XXXXXXXX")
trap 'rm -rf "$temporary"' EXIT
iconset="$temporary/TYEHub.iconset"
mkdir -p "$iconset" "$(dirname "$destination")"

while read -r name size; do
    sips -z "$size" "$size" "$source" --out "$iconset/$name" >/dev/null
done <<'SIZES'
icon_16x16.png 16
icon_16x16@2x.png 32
icon_32x32.png 32
icon_32x32@2x.png 64
icon_128x128.png 128
icon_128x128@2x.png 256
icon_256x256.png 256
icon_256x256@2x.png 512
icon_512x512.png 512
icon_512x512@2x.png 1024
SIZES

iconutil -c icns "$iconset" -o "$destination"
