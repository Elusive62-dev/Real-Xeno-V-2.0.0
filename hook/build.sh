#!/bin/sh
# Builds the 32-bit game hook (AI.exe is a 32-bit program) as xinput1_3.dll.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
# one revision across the package: the installer and the native parts must agree
rev=$(sed -n 's/^#define CIS_REVISION "\(.*\)"$/\1/p' "$ROOT/listener/src/shared.h")
name=$(sed -n 's/^#define CIS_REVISION_NAME "\(.*\)"$/\1/p' "$ROOT/listener/src/shared.h")
grep -q "^VERSION = \"$rev\"$" "$ROOT/real_xeno.py" && grep -q "^REVISION_NAME = \"$name\"" "$ROOT/real_xeno.py" || { echo "revision in shared.h ($rev $name) does not match real_xeno.py"; exit 1; }
cd "$(dirname "$0")"
mkdir -p out
i686-w64-mingw32-g++ -std=c++17 -O2 -Wall -shared -static -s -fno-exceptions \
  -o out/xinput1_3.dll src/hook.cpp src/game.cpp src/xinput1_3.def -lbcrypt -Wl,--enable-stdcall-fixup,--kill-at
echo built out/xinput1_3.dll
# the build check this hook relies on must match the game build the research and the diagnostics report give
grep -q 'GAME_SHA256_HEX "dde66521798aae8c39ed4e7a3400f561fcecfff83619d1426b9e0cedf5819a90"' src/game.h || { echo "game hash wrong in src/game.h"; exit 1; }
