#!/bin/sh
set -eu

workspace=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd -P)
app="$workspace/TYE Hub.app"
mkdir -p "$app/Contents/MacOS"
cp "$workspace/hub/tools/Info.plist" "$app/Contents/Info.plist"
/usr/bin/clang -std=c11 -D_DARWIN_C_SOURCE -Wall -Wextra -Werror \
    "$workspace/hub/tools/TYEHubLauncher.c" \
    -o "$app/Contents/MacOS/TYEHub"
sh "$workspace/hub/tools/build_app_icon.sh"
plutil -lint "$app/Contents/Info.plist"
