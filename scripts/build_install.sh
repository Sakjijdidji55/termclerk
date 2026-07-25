#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"
mkdir -p bin
cp -f build/termclerk bin/termclerk 2>/dev/null || cp -f build/termclerk.exe bin/termclerk.exe
PREFIX="${HOME}/.local"
mkdir -p "${PREFIX}/bin"
cp -f bin/termclerk "${PREFIX}/bin/termclerk" 2>/dev/null || cp -f bin/termclerk.exe "${PREFIX}/bin/termclerk"
echo "Installed to ${PREFIX}/bin/termclerk"
