#!/bin/sh
# Builds ClaudeIsListening.exe with MinGW-w64 (cross-compiling from Linux works).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
# one revision across the package: the installer and the native parts must agree
rev=$(sed -n 's/^#define CIS_REVISION "\(.*\)"$/\1/p' "$ROOT/listener/src/shared.h")
name=$(sed -n 's/^#define CIS_REVISION_NAME "\(.*\)"$/\1/p' "$ROOT/listener/src/shared.h")
grep -q "^VERSION = \"$rev\"$" "$ROOT/real_xeno.py" && grep -q "^REVISION_NAME = \"$name\"" "$ROOT/real_xeno.py" || { echo "revision in shared.h ($rev $name) does not match real_xeno.py"; exit 1; }
cd "$(dirname "$0")"
mkdir -p out
x86_64-w64-mingw32-g++ -std=c++17 -O2 -municode -D__USE_MINGW_ANSI_STDIO=1 -DUNICODE -D_UNICODE \
  -Wall -Wno-unknown-pragmas -static -s -o out/ClaudeIsListening.exe src/listener.cpp \
  -lole32 -lmmdevapi -luuid -lksuser -ladvapi32
echo built out/ClaudeIsListening.exe
