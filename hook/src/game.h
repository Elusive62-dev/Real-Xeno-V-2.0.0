// Everything that depends on the exact build of AI.exe lives behind this header.
#pragma once
#include <stdint.h>

#include "../../listener/src/shared.h"
#define HOOK_VERSION CIS_REVISION " \"" CIS_REVISION_NAME "\""

// Steam build of 17 Feb 2015 (the current one). Compared as text so it can't be mistyped into bytes.
#define GAME_SHA256_HEX "dde66521798aae8c39ed4e7a3400f561fcecfff83619d1426b9e0cedf5819a90"

void hook_log(const char* fmt, ...);

// Attach to the game's AI update. `base` is where AI.exe is loaded.
bool game_install(uintptr_t base);
bool game_install_at(uint8_t* fn);
// Called on the game thread from that update with the update's own object. Make Ripley produce
// a noise of this level (1 soft .. 4 shout). Returns true if the game was given one.
bool game_make_noise(void* manager, int level);
// Implemented in hook.cpp: what the detour calls.
extern "C" void __cdecl cis_on_ai_update(void* manager);
