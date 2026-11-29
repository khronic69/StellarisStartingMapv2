#!/bin/bash
# Build the Mac library into Application Support. Does not change Steam or the game.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
exec /usr/bin/python3 "$ROOT/mac/install.py" --build-only "$@"
