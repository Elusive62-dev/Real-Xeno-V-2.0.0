// The parts of the hook that depend on AI.exe (Steam build of 17 Feb 2015).
// Addresses are relative to the module and are only used after the full-file SHA-256 matched.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <string.h>
#include "game.h"

// The director's ("menace manager") fixed update: runs on the game thread, every AI tick, only
// while a level with the alien is running (called from the AI tick at +0x003d4f30 under its
// critical section, right before the engine's own console noise detector at +0x00282d90 and the
// sound-message consumer at +0x003c2450; skipped in menus, pause and loading screens).
static const uint32_t RVA_MENACE_FIXED_UPDATE = 0x002fbeb0;
// sub esp,1Ch / push ebx / push esi / mov esi,ecx: 7 bytes with nothing position-dependent in them
static const uint8_t PROLOGUE[7] = {0x83, 0xec, 0x1c, 0x53, 0x56, 0x8b, 0xf1};

#ifndef CIS_TEST
static_assert(sizeof(uintptr_t) == 4, "AI.exe hook must be built as 32-bit x86");

// Engine globals and sound-message pipeline, reverse-engineered from AI.exe (Steam 17 Feb 2015).
// All addresses are module-relative RVAs because AI.exe has DYNAMIC_BASE (ASLR) enabled.
static const uint32_t RVA_WORLD_SERVICES_PTR   = 0x012f0c88;  // WorldServices* (char_mgr=+0x08, sound_dispatcher=+0x18)
static const uint32_t RVA_GAME_TIME_DBL        = 0x012410a8;  // double current_game_time
static const uint32_t RVA_EXT_SOUND_MSG_CTOR   = 0x000468b0;  // ExtSoundMessage ctor (60 B, HEARD_MOVEMENT), ret 0x1c
static const uint32_t RVA_BROADCAST_EXT_SOUND  = 0x000574d0;  // AISoundDispatcher::broadcast(ExtSoundMessage), ret 0x08
static const uint32_t RVA_BASE_SOUND_MSG_CTOR  = 0x00046850;  // BaseSoundMessage ctor (52 B, HEARD_COMBAT), ret 0x14
static const uint32_t RVA_BROADCAST_BASE_SOUND = 0x001772f0;  // AISoundDispatcher::broadcast(BaseSoundMessage), ret 0x08

// Non-relocated prologue bytes verified before attaching. For RVA_BROADCAST_EXT_SOUND (+0x000574d0),
// bytes 3..6 hold an ASLR-relocated SEH handler pointer and are intentionally skipped.
static const uint8_t PROLOGUE_EXT_CTOR[16] = {
    0x8b, 0xc1, 0x8b, 0x4c, 0x24, 0x04, 0x66, 0x0f, 0xef, 0xc0, 0x66, 0x0f, 0xd6, 0x40, 0x04, 0x89
};
static const uint8_t PROLOGUE_BROADCAST_EXT_HEAD[3] = {0x6a, 0xff, 0x68};
static const uint8_t PROLOGUE_BROADCAST_EXT_TAIL[9] = {
    0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x50, 0x64, 0x89
};
static const uint8_t PROLOGUE_BASE_CTOR[16] = {
    0x8b, 0xc1, 0x8b, 0x4c, 0x24, 0x04, 0x66, 0x0f, 0xef, 0xc0, 0x66, 0x0f, 0xd6, 0x40, 0x04, 0xf3
};
static const uint8_t PROLOGUE_BROADCAST_BASE[16] = {
    0x8b, 0x44, 0x24, 0x04, 0x56, 0x8b, 0xf1, 0x50, 0x8d, 0x4e, 0x3c, 0xe8, 0x00, 0x77, 0xfe, 0xff
};

// Offsets inside WorldServices, CharacterManager and Player (verified against +0x00282d90 and +0x003d5037).
static const uintptr_t OFF_WORLD_CHAR_MGR         = 0x08;
static const uintptr_t OFF_WORLD_SOUND_DISPATCHER = 0x18;
static const uintptr_t OFF_CHARMGR_PLAYERS        = 0x80;
static const uintptr_t OFF_CHARMGR_PLAYER_COUNT   = 0x84;
static const uintptr_t OFF_CHARMGR_SILENT_GUARD   = 0x9d5c;  // non-zero suppresses noise (checked at +0x00282db6)
static const uintptr_t OFF_PLAYER_ENTITY_ID       = 0x54;    // 8-byte entity ID (returned by +0x0037a2f0)
static const uintptr_t OFF_PLAYER_POS             = 0x70;    // float[3] world position (x, y, z)
static const uintptr_t OFF_PLAYER_STATE           = 0x32c;   // 4 = dead/disabled (checked at +0x00282dc6)
static const uint32_t  PLAYER_STATE_DISABLED      = 4;

typedef void* (__attribute__((__thiscall__)) *ExtSoundMsgCtorFn)(
    void* self,
    int32_t msg_type,
    const float* pos,
    float game_time,
    const uint32_t* entity_id,
    float loudness,
    const uint8_t* flags,
    uint32_t flag3a
);
typedef void (__attribute__((__thiscall__)) *BroadcastSoundFn)(
    void* dispatcher,
    const void* msg,
    uint32_t replace_existing
);
typedef void* (__attribute__((__thiscall__)) *BaseSoundMsgCtorFn)(
    void* self,
    int32_t msg_type,
    const float* pos,
    float game_time,
    const uint32_t* entity_id,
    float loudness
);

static uintptr_t g_game_base = 0;

template <typename T>
static inline T read_mem(const void* addr) {
    T v;
    memcpy(&v, addr, sizeof(T));
    return v;
}

static inline bool finite_f(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof(u));
    return (u & 0x7f800000u) != 0x7f800000u;
}

static bool verify_sound_api(uintptr_t base) {
    const uint8_t* p_ext_ctor = (const uint8_t*)(base + RVA_EXT_SOUND_MSG_CTOR);
    const uint8_t* p_ext_bcast = (const uint8_t*)(base + RVA_BROADCAST_EXT_SOUND);
    const uint8_t* p_base_ctor = (const uint8_t*)(base + RVA_BASE_SOUND_MSG_CTOR);
    const uint8_t* p_base_bcast = (const uint8_t*)(base + RVA_BROADCAST_BASE_SOUND);
    if (memcmp(p_ext_ctor, PROLOGUE_EXT_CTOR, sizeof PROLOGUE_EXT_CTOR) != 0) {
        hook_log("ExtSoundMessage ctor at +0x%08x does not match expected bytes: not attaching", (unsigned)RVA_EXT_SOUND_MSG_CTOR);
        return false;
    }
    if (memcmp(p_ext_bcast, PROLOGUE_BROADCAST_EXT_HEAD, sizeof PROLOGUE_BROADCAST_EXT_HEAD) != 0 ||
        memcmp(p_ext_bcast + 7, PROLOGUE_BROADCAST_EXT_TAIL, sizeof PROLOGUE_BROADCAST_EXT_TAIL) != 0) {
        hook_log("AISoundDispatcher::broadcast(ext) at +0x%08x does not match expected bytes: not attaching", (unsigned)RVA_BROADCAST_EXT_SOUND);
        return false;
    }
    if (memcmp(p_base_ctor, PROLOGUE_BASE_CTOR, sizeof PROLOGUE_BASE_CTOR) != 0) {
        hook_log("BaseSoundMessage ctor at +0x%08x does not match expected bytes: not attaching", (unsigned)RVA_BASE_SOUND_MSG_CTOR);
        return false;
    }
    if (memcmp(p_base_bcast, PROLOGUE_BROADCAST_BASE, sizeof PROLOGUE_BROADCAST_BASE) != 0) {
        hook_log("AISoundDispatcher::broadcast(base) at +0x%08x does not match expected bytes: not attaching", (unsigned)RVA_BROADCAST_BASE_SOUND);
        return false;
    }
    return true;
}
#endif

extern "C" {
uint8_t* cis_tramp = nullptr;  // the 7 original bytes, then a jump back into the function
void cis_detour_stub();
}

// Saves everything the game could be relying on (the general registers, the flags, and the whole
// floating-point and SSE state: a game built with whole-program optimisation may pass values in
// registers the usual calling rules call scratch), hands the update's `this` (ECX) to
// cis_on_ai_update, then puts it all back and runs the original function as if nothing happened.
asm(".text\n"
    ".globl _cis_detour_stub\n"
    "_cis_detour_stub:\n"
    "  pushal\n"
    "  pushfl\n"
    "  movl %esp, %ebp\n"          // EBP is already saved by pushal; it survives the call below
    "  subl $512, %esp\n"
    "  andl $-16, %esp\n"          // fxsave needs 512 bytes at a 16-byte boundary
    "  fxsave (%esp)\n"
    "  cld\n"
    "  pushl %ecx\n"
    "  call _cis_on_ai_update\n"
    "  addl $4, %esp\n"
    "  fxrstor (%esp)\n"
    "  movl %ebp, %esp\n"
    "  popfl\n"
    "  popal\n"
    "  jmp *_cis_tramp\n");

// Every other thread of the game is stopped while the seven bytes are replaced, so none can be
// part-way through them. Nothing here may log or allocate while they are stopped: one of them may
// be holding the lock that needs.
struct Frozen {
    HANDLE h[512];
    int n;
};
static Frozen g_frozen;   // plain data, zeroed at load: too big for a small thread's stack
// Returns false if a stopped thread is inside [from, from+len): the caller lets go and tries again.
// Takes the snapshot BEFORE suspending any thread so CreateToolhelp32Snapshot never deadlocks on
// a suspended thread's heap lock; breaks early as soon as a thread is found inside the prologue.
static bool freeze_others(Frozen& f, const uint8_t* from, size_t len) {
    f.n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    bool clear = true;
    for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
        if (f.n >= 512) { clear = false; break; }
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
        if (!h) continue;   // it ended between the list being taken and now
        if (SuspendThread(h) == (DWORD)-1) { CloseHandle(h); continue; }
        f.h[f.n++] = h;
        CONTEXT c;
        c.ContextFlags = CONTEXT_CONTROL;
        if (!GetThreadContext(h, &c) || ((uintptr_t)c.Eip >= (uintptr_t)from && (uintptr_t)c.Eip < (uintptr_t)from + len)) {
            clear = false;
            break;
        }
    }
    CloseHandle(snap);
    return clear;
}
static void thaw(Frozen& f) {
    for (int i = 0; i < f.n; i++) {
        ResumeThread(f.h[i]);
        CloseHandle(f.h[i]);
    }
    f.n = 0;
}

bool game_install_at(uint8_t* fn) {
    if (memcmp(fn, PROLOGUE, sizeof PROLOGUE) != 0) {
        hook_log("the AI update does not start as expected: not touching it");
        return false;
    }
    if (cis_tramp) return false;   // already attached
    // written as data, then made executable: never writable and executable at once
    uint8_t* t = (uint8_t*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!t) return false;
    memcpy(t, fn, sizeof PROLOGUE);
    t[7] = 0xE9;
    int32_t back = (int32_t)((fn + sizeof PROLOGUE) - (t + 12));
    memcpy(t + 8, &back, 4);
    DWORD old;
    if (!VirtualProtect(t, 64, PAGE_EXECUTE_READ, &old)) { VirtualFree(t, 0, MEM_RELEASE); return false; }
    FlushInstructionCache(GetCurrentProcess(), t, 12);
    cis_tramp = t;

    if (!VirtualProtect(fn, sizeof PROLOGUE, PAGE_EXECUTE_READWRITE, &old)) {
        cis_tramp = nullptr;
        VirtualFree(t, 0, MEM_RELEASE);
        return false;
    }
    uint8_t patch[7];
    patch[0] = 0xE9;
    int32_t to_stub = (int32_t)((uint8_t*)&cis_detour_stub - (fn + 5));
    memcpy(patch + 1, &to_stub, 4);
    patch[5] = 0x90;
    patch[6] = 0x90;
    Frozen& frozen = g_frozen;
    bool done = false;
    for (int attempt = 0; attempt < 100 && !done; attempt++) {
        if (freeze_others(frozen, fn, sizeof PROLOGUE)) {
            if (((uintptr_t)fn & 7) == 0) {
                // Aligned (true for RVA 0x002fbeb0): write all 7 patch bytes + preserved byte 7
                // in a single atomic 8-byte cmpxchg8b store.
                uint8_t q[8];
                memcpy(q, patch, sizeof patch);
                q[7] = fn[7];
                LONG64 val;
                memcpy(&val, q, 8);
                InterlockedExchange64((volatile LONG64*)fn, val);
            } else {
                memcpy(fn, patch, sizeof patch);
            }
            FlushInstructionCache(GetCurrentProcess(), fn, sizeof PROLOGUE);
            done = true;
        }
        thaw(frozen);
        if (!done) Sleep(10);   // a thread was in the middle of those bytes: let it move on
    }
    VirtualProtect(fn, sizeof PROLOGUE, old, &old);
    if (!done) {
        // the function is untouched and nothing can reach the jump-back: give its memory back
        cis_tramp = nullptr;
        VirtualFree(t, 0, MEM_RELEASE);
        hook_log("could not find a safe moment to attach to the AI update");
        return false;
    }
    return true;
}

bool game_install(uintptr_t base) {
#ifndef CIS_TEST
    if (!base || !verify_sound_api(base)) return false;
    g_game_base = base;
    MemoryBarrier();
#endif
    if (!game_install_at((uint8_t*)(base + RVA_MENACE_FIXED_UPDATE))) {
#ifndef CIS_TEST
        g_game_base = 0;
#endif
        return false;
    }
    hook_log("attached to the AI update at +0x%08x", (unsigned)RVA_MENACE_FIXED_UPDATE);
    return true;
}

#ifdef CIS_TEST
volatile LONG cis_test_noises[5];
bool game_make_noise(void* manager, int level) {
    (void)manager;
    InterlockedIncrement(&cis_test_noises[level]);
    return true;
}
#else
bool game_make_noise(void* manager, int level) {
    // Runs on the game thread inside MENACE_FIXED_UPDATE (under the AI critical section, right
    // before queued sound messages are consumed at +0x003c2450). Never logs or allocates directly.
    (void)manager;
    uintptr_t base = g_game_base;
    if (!base || level < 1 || level > 4) return false;

    const uint8_t* world = read_mem<const uint8_t*>((const uint8_t*)(base + RVA_WORLD_SERVICES_PTR));
    if (!world) return false;
    const uint8_t* char_mgr = read_mem<const uint8_t*>(world + OFF_WORLD_CHAR_MGR);
    void* dispatcher = read_mem<void*>(world + OFF_WORLD_SOUND_DISPATCHER);
    if (!char_mgr || !dispatcher) return false;

    // Match Creative Assembly's own console noise detector (+0x00282db6 / +0x00282dc6).
    if (read_mem<uint8_t>(char_mgr + OFF_CHARMGR_SILENT_GUARD) != 0) return false;
    uint32_t n_players = read_mem<uint32_t>(char_mgr + OFF_CHARMGR_PLAYER_COUNT);
    if (n_players == 0) return false;
    const uint8_t* const* players = read_mem<const uint8_t* const*>(char_mgr + OFF_CHARMGR_PLAYERS);
    if (!players) return false;
    const uint8_t* player = read_mem<const uint8_t*>(players);
    if (!player) return false;
    if (read_mem<uint32_t>(player + OFF_PLAYER_STATE) == PLAYER_STATE_DISABLED) return false;

    float pos[3];
    memcpy(pos, player + OFF_PLAYER_POS, sizeof pos);
    if (!finite_f(pos[0]) || !finite_f(pos[1]) || !finite_f(pos[2])) return false;

    float now = (float)read_mem<double>((const uint8_t*)(base + RVA_GAME_TIME_DBL));
    if (!finite_f(now) || now < 0.0f) return false;

    uint32_t entity_id[2];
    memcpy(entity_id, player + OFF_PLAYER_ENTITY_ID, sizeof entity_id);

    // Loudness mapping grounded in DATA/CHR_INFO/ATTRIBUTES/THE_PLAYER.BML (footsteps 0.20..0.60),
    // Creative Assembly's console Kinect noise detector (+0x00282d90: 0.75 and 1.00), and
    // weapon/heavy-impact combat sounds (+0x00178136: msg_type 1, loudness 1.00):
    //   1 soft    -> HEARD_MOVEMENT (0), 0.35f, flags {1,0,0,0,0,0} (quiet step; occluded; backstage ignores)
    //   2 talking -> HEARD_MOVEMENT (0), 0.75f, flags {1,0,0,0,0,0} (CA Kinect lvl 1; occluded; backstage ignores)
    //   3 loud    -> HEARD_MOVEMENT (0), 1.00f, flags {0,0,0,0,0,0} (CA Kinect lvl 2; occluded; backstage hears)
    //   4 shout   -> HEARD_COMBAT   (1), 1.00f                      (gunshot/heavy impact; pulls from vents)
    alignas(8) uint8_t msg[64] = {};
    if (level == 4) {
        auto ctor = (BaseSoundMsgCtorFn)(base + RVA_BASE_SOUND_MSG_CTOR);
        auto broadcast = (BroadcastSoundFn)(base + RVA_BROADCAST_BASE_SOUND);
        void* built = ctor(msg, 1, pos, now, entity_id, 1.0f);
        broadcast(dispatcher, built, 0);
        return true;
    }

    static const float LOUDNESS[4] = {0.0f, 0.35f, 0.75f, 1.00f};
    uint8_t flags[6] = {
        (uint8_t)(level < 3 ? 1 : 0),  // flags[0]: 1 = backstage alien ignores, 0 = backstage alien hears
        0,                              // flags[1]: 0 = use SndNodeNetwork wall/door occlusion
        0,                              // flags[2]: 0 = do not ignore player sound
        0, 0, 0
    };
    auto ctor = (ExtSoundMsgCtorFn)(base + RVA_EXT_SOUND_MSG_CTOR);
    auto broadcast = (BroadcastSoundFn)(base + RVA_BROADCAST_EXT_SOUND);
    void* built = ctor(msg, 0, pos, now, entity_id, LOUDNESS[level], flags, 0);
    broadcast(dispatcher, built, 0);
    return true;
}
#endif
