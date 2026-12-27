#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
make all v9 kvspace-cli
export DYLD_LIBRARY_PATH="$PWD/lib${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
export LD_LIBRARY_PATH="$PWD/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec python3 -B tutorial/test.py --no-build --kvspace="shm://${TMPDIR:-/tmp}/kvlang-tutorial" "$@"
