#!/bin/sh
# Test build of the hook (no game hash check, a stand-in for the noise call) and a test program
# named AI.exe that loads it the way the game does.
set -e
cd "$(dirname "$0")/.."
mkdir -p out/test
i686-w64-mingw32-g++ -std=c++17 -O2 -Wall -shared -static -s -DCIS_TEST \
  -o out/test/xinput1_3.dll src/hook.cpp src/game.cpp src/xinput1_3.def -lbcrypt -Wl,--enable-stdcall-fixup,--kill-at
# AI.exe imports XInput by number (2, 3 and 4), not by name, so the test program does too
i686-w64-mingw32-dlltool -d test/xinput_by_number.def -l out/test/libxinput1_3.a -k
i686-w64-mingw32-g++ -std=c++17 -O1 -Wall -msse2 -static -o out/test/AI.exe test/hosttest.cpp -Lout/test -lxinput1_3
echo built out/test
