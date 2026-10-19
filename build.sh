#!/bin/bash
# Build the starting-position map. The right-click menu is not linked.
# Steam still loads ~/stellaris-cheat-menu/libcheatmenu.dylib.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
CHEAT="$(cd "$ROOT/../stellaris-cheat-menu" && pwd)"
GAME="/Volumes/Storage/SteamLibrary/steamapps/common/Stellaris/stellaris.app/Contents/MacOS/stellaris"

clang -arch arm64 -DSTARTMAP_BINDCHECK -o /tmp/startmap-bindcheck "$ROOT/bind.c"
/tmp/startmap-bindcheck "$GAME"
/tmp/startmap-bindcheck "$GAME" ReorderPlayerLocations
rm -f /tmp/startmap-bindcheck

clang -arch arm64 -dynamiclib -fobjc-arc -lc++ \
    -framework AppKit -framework Foundation -framework CoreVideo \
    -o /tmp/libcheatmenu.dylib \
    "$ROOT/bind.c" "$ROOT/galaxy.mm" "$ROOT/startmap.m"
codesign -s - /tmp/libcheatmenu.dylib

clang -arch arm64 -fobjc-arc -DSTARTMAP_STANDALONE \
    -framework AppKit -framework Foundation -framework CoreVideo \
    -o /tmp/startmap \
    "$ROOT/startmap.m"
codesign -s - /tmp/startmap

cp /tmp/libcheatmenu.dylib "$CHEAT/libcheatmenu.dylib.new"
mv "$CHEAT/libcheatmenu.dylib.new" "$CHEAT/libcheatmenu.dylib"
cp /tmp/startmap "$ROOT/startmap.new"
mv "$ROOT/startmap.new" "$ROOT/startmap"
rm -f "$CHEAT/startmap"
echo INSTALLED
