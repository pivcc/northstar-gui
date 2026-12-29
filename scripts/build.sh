#!/usr/bin/env bash
# Thin wrapper around build.py. See scripts/build.py for the real logic.
#
#   bash scripts/build.sh --target=offline --verify
#
# Python drives the build so native Windows tools (meson/ninja/cmake) get a
# correct Windows TEMP/TMP/PATH regardless of which shell launches the script.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="${NS_ROOT:-$(cd "$SCRIPT_DIR/.." && pwd)}"
if [[ -d /c/msys64/ucrt64/bin ]]; then
  export PATH="/c/msys64/ucrt64/bin:$PATH"
fi
PY="$(command -v python3 || command -v python)"
exec "$PY" "$ROOT/scripts/build.py" "$@"
