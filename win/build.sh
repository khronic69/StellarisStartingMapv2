#!/bin/bash
# Host bindcheck, then the Windows DLL and launcher. Nothing is copied into the game.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="$ROOT/out"
mkdir -p "$OUT"
EXE="${1:-/Volumes/Storage/CrossOverSteamLibrary/steamapps/common/Stellaris/stellaris.exe}"
clang -O2 -Wall -DSTARTMAP_BINDCHECK -o "$OUT/bindcheck" "$ROOT/bind.c" "$ROOT/decode.c"
"$OUT/bindcheck" "$EXE"
"$OUT/bindcheck" "$EXE" "Invalid star class"
CC="${MINGW:-x86_64-w64-mingw32-gcc}"
"$CC" -mcrtdll=msvcrt -shared -O2 -Wall -static-libgcc -o "$OUT/startmap.dll" \
    "$ROOT/galaxy.c" "$ROOT/map.c" "$ROOT/bind.c" "$ROOT/decode.c" \
    -lgdi32 -luser32 -lkernel32
"$CC" -mcrtdll=msvcrt -O2 -Wall -mconsole -static-libgcc -o "$OUT/launch.exe" "$ROOT/launch.c" -lkernel32
echo "built $OUT/startmap.dll"
echo "built $OUT/launch.exe"
