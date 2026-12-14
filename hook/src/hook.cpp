// Real Xeno game hook: lets the alien hear what Claude is Listening hears.
//
// It is loaded by the game as xinput1_3.dll (the controller library the game asks for), passes
// every controller call straight through to Windows' own copy, and adds one thing: on the game's
// own AI update it checks for a new noise from Claude is Listening and, if there is one, makes
// Ripley produce that noise in the game, so the alien hears it by the game's own rules.
//
// It does nothing at all unless the game is the exact build it was written for (checked by the
// SHA-256 of AI.exe), and nothing while Claude is Listening is closed or muted.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../listener/src/shared.h"
#include "game.h"

// ------------------------------------------------------------------------------------------------
// log, next to AI.exe
// ------------------------------------------------------------------------------------------------
static CRITICAL_SECTION g_log_cs;
static wchar_t g_game_dir[MAX_PATH];

void hook_log(const char* fmt, ...) {
    char line[512];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(line, sizeof line, "%02d:%02d:%02d.%03d  ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a;
    va_start(a, fmt);
    n += vsnprintf(line + n, sizeof line - n - 2, fmt, a);
    va_end(a);
    if (n > (int)sizeof line - 3) n = sizeof line - 3;
    line[n++] = '\r';
    line[n++] = '\n';
    EnterCriticalSection(&g_log_cs);
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\real_xeno_hook.log", g_game_dir);
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(f, line, n, &w, nullptr);
        CloseHandle(f);
    }
    LeaveCriticalSection(&g_log_cs);
}

// ------------------------------------------------------------------------------------------------
// XInput pass-through
// ------------------------------------------------------------------------------------------------
static HMODULE g_real = nullptr;
static int g_real_ver = 0;  // 13 = xinput1_3, 14 = xinput1_4, 910 = xinput9_1_0
static INIT_ONCE g_real_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK load_real(PINIT_ONCE, PVOID, PVOID*) {
    // Never load by bare name: that would find this file again.
    wchar_t sys[MAX_PATH], path[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);  // a 32-bit game on 64-bit Windows is sent to SysWOW64 automatically
    struct Cand { const wchar_t* name; int ver; };
    const Cand cands[] = {{L"xinput1_3.dll", 13}, {L"xinput1_4.dll", 14}, {L"xinput9_1_0.dll", 910}};
    for (const Cand& c : cands) {
        swprintf(path, MAX_PATH, L"%ls\\%ls", sys, c.name);
        g_real = LoadLibraryW(path);
        if (g_real) { g_real_ver = c.ver; break; }
    }
    return TRUE;
}
// By name for documented exports (ordinal numbers differ across XInput versions).
static FARPROC real(const char* name) {
    InitOnceExecuteOnce(&g_real_once, load_real, nullptr, nullptr);
    return g_real ? GetProcAddress(g_real, name) : nullptr;
}
// Undocumented XInput 1.3 ordinals (@100..@103, used by Steam Overlay / Steam Input):
// only forwarded when the matching XInput version is loaded, never against xinput9_1_0.
static FARPROC real_ordinal(WORD ord) {
    InitOnceExecuteOnce(&g_real_once, load_real, nullptr, nullptr);
    if (!g_real) return nullptr;
    if (g_real_ver == 13 || (g_real_ver == 14 && ord == 100))
        return GetProcAddress(g_real, (LPCSTR)(uintptr_t)ord);
    return nullptr;
}
static FARPROC resolve_name_cached(void* volatile* slot, const char* name) {
    void* cur = InterlockedCompareExchangePointer(slot, nullptr, nullptr);
    if (!cur) {
        FARPROC fn = real(name);
        void* val = fn ? (void*)fn : (void*)(uintptr_t)1;  // sentinel: missing, don't re-query every call
        InterlockedExchangePointer(slot, val);
        cur = val;
    }
    return cur == (void*)(uintptr_t)1 ? nullptr : (FARPROC)cur;
}
static FARPROC resolve_ord_cached(void* volatile* slot, WORD ord) {
    void* cur = InterlockedCompareExchangePointer(slot, nullptr, nullptr);
    if (!cur) {
        FARPROC fn = real_ordinal(ord);
        void* val = fn ? (void*)fn : (void*)(uintptr_t)1;
        InterlockedExchangePointer(slot, val);
        cur = val;
    }
    return cur == (void*)(uintptr_t)1 ? nullptr : (FARPROC)cur;
}

extern "C" {
// A function the installed XInput doesn't have answers "no controller", as XInput itself would.
#define PASS(ret, name, params, args, fail)                                      \
    __declspec(dllexport) ret WINAPI name params {                              \
        static void* volatile slot = nullptr;                                    \
        FARPROC p = resolve_name_cached(&slot, #name);                           \
        if (!p) return fail;                                                     \
        return ((ret(WINAPI*) params)p) args;                                    \
    }
#define PASS_ORD(ret, name, ord, params, args, fail)                             \
    __declspec(dllexport) ret WINAPI name params {                              \
        static void* volatile slot = nullptr;                                    \
        FARPROC p = resolve_ord_cached(&slot, ord);                              \
        if (!p) return fail;                                                     \
        return ((ret(WINAPI*) params)p) args;                                    \
    }
PASS(DWORD, XInputGetState, (DWORD i, void* s), (i, s), ERROR_DEVICE_NOT_CONNECTED)
PASS(DWORD, XInputSetState, (DWORD i, void* v), (i, v), ERROR_DEVICE_NOT_CONNECTED)
PASS(DWORD, XInputGetCapabilities, (DWORD i, DWORD f, void* c), (i, f, c), ERROR_DEVICE_NOT_CONNECTED)
PASS(DWORD, XInputGetDSoundAudioDeviceGuids, (DWORD i, GUID* r, GUID* c), (i, r, c), ERROR_DEVICE_NOT_CONNECTED)
PASS(DWORD, XInputGetBatteryInformation, (DWORD i, BYTE t, void* b), (i, t, b), ERROR_DEVICE_NOT_CONNECTED)
PASS(DWORD, XInputGetKeystroke, (DWORD i, DWORD r, void* k), (i, r, k), ERROR_DEVICE_NOT_CONNECTED)
__declspec(dllexport) void WINAPI XInputEnable(BOOL on) {
    static void* volatile slot = nullptr;
    FARPROC p = resolve_name_cached(&slot, "XInputEnable");
    if (p) ((void(WINAPI*)(BOOL))p)(on);
}
PASS_ORD(DWORD, XInputGetStateEx, 100, (DWORD i, void* s), (i, s), ERROR_DEVICE_NOT_CONNECTED)
PASS_ORD(DWORD, XInputWaitForGuideButton, 101, (DWORD i, DWORD f, void* u), (i, f, u), ERROR_DEVICE_NOT_CONNECTED)
PASS_ORD(DWORD, XInputCancelGuideButtonWait, 102, (DWORD i), (i), ERROR_DEVICE_NOT_CONNECTED)
PASS_ORD(DWORD, XInputPowerOffController, 103, (DWORD i), (i), ERROR_DEVICE_NOT_CONNECTED)
}

// ------------------------------------------------------------------------------------------------
// the link to Claude is Listening
// ------------------------------------------------------------------------------------------------
// The link is opened by the heartbeat thread only (about four times a second until it exists);
// the game thread never does more than read one pointer.
static HANDLE g_map = nullptr;
static CisShared* volatile g_shared = nullptr;
static int64_t g_seen_seq = -1;      // game thread only
static bool g_seq_primed = false;    // game thread only
static volatile LONG g_heard = 0;
static volatile LONG g_last_level = 0, g_last_source = 0, g_logged_heard = 0;
static volatile uint64_t g_last_update_tick = 0;

static CisShared* open_shared() {
    if (g_shared) return g_shared;
    // Request only read+write (not FILE_MAP_ALL_ACCESS, which asks for WRITE_DAC/WRITE_OWNER
    // and can fail across integrity levels).
    HANDLE map = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, CIS_SHARED_NAME);
    if (!map) return nullptr;
    CisShared* s = (CisShared*)MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(CisShared));
    if (!s) {
        CloseHandle(map);
        return nullptr;
    }
    if (s->magic != CIS_SHARED_MAGIC || s->version != CIS_SHARED_VERSION || s->size != sizeof(CisShared)) {
        UnmapViewOfFile((void*)s);
        CloseHandle(map);   // never pin an incompatible or half-initialised section alive
        return nullptr;
    }
    MemoryBarrier();
    g_map = map;
    g_shared = s;
    hook_log("linked to Claude is Listening");
    return s;
}

// Read the latest noise, if there is a new one and the detector is alive and not muted.
// Ages are worked out as signed numbers: the detector's clock reading can be a moment newer than
// the one taken here, and that must read as "just now", not as an enormous age.
static int take_noise(int* source) {
    CisShared* s = g_shared;
    if (!s) return 0;
    int64_t a = cis_load64(&s->seq);
    if (a & 1) return 0;           // being written this instant: look again on the next update
    MemoryBarrier();
    int level = s->level, src = s->source;
    int64_t when = (int64_t)cis_load_u64(&s->noise_tick);
    int muted = s->muted;
    int64_t beat = (int64_t)cis_load_u64(&s->heartbeat);
    MemoryBarrier();
    if (cis_load64(&s->seq) != a) return 0;     // changed while it was being read: next update
    if (g_seq_primed && a == g_seen_seq) return 0;
    // Taken or thrown away, this noise is dealt with: tell the detector, so that it knows the next
    // one will not be writing over something the game is still waiting to hear.
    InterlockedExchange64((volatile LONG64*)&s->hook_seen_seq, a);
    g_seen_seq = a;
    if (!g_seq_primed) {           // anything said before the game was listening is ignored
        g_seq_primed = true;
        return 0;
    }
    int64_t now = (int64_t)GetTickCount64();
    if (!beat || now - beat > 2000 || muted) return 0;   // detector closed, frozen or muted
    if (now - when > CIS_STALE_MS) return 0;             // stale: the game was paused or loading
    *source = src;
    return (level >= 1 && level <= 4) ? level : 0;
}

// Keeps Claude is Listening's "game hook" line up to date.
static DWORD WINAPI heartbeat_thread(void*) {
    for (;;) {
        CisShared* s = open_shared();
        if (s) {
            uint64_t now = GetTickCount64();
            uint64_t last = cis_load_u64(&g_last_update_tick);
            s->hook_state = (last && (int64_t)(now - last) < 2000) ? 2 : 1;
            s->hook_heard = g_heard;
            cis_store_u64(&s->hook_heartbeat, now);
        }
        // logging happens here, never on the game thread
        LONG heard = g_heard;
        if (heard != g_logged_heard) {
            g_logged_heard = heard;
            hook_log("noise %ld from %s passed to the game (%ld so far)", (long)g_last_level,
                     g_last_source == CIS_SRC_MIC ? "your mic" : "Discord", (long)heard);
        }
        Sleep(250);
    }
    return 0;
}

// ------------------------------------------------------------------------------------------------
// on the game's AI update (game thread)
// ------------------------------------------------------------------------------------------------
extern "C" __attribute__((force_align_arg_pointer)) void __cdecl cis_on_ai_update(void* manager) {
#ifdef CIS_TEST
    // trample every SSE register and the x87 stack on purpose: the test checks the game gets them back
    asm volatile("pxor %%xmm0,%%xmm0; pxor %%xmm1,%%xmm1; pxor %%xmm2,%%xmm2; pxor %%xmm3,%%xmm3;"
                 "pxor %%xmm4,%%xmm4; pxor %%xmm5,%%xmm5; pxor %%xmm6,%%xmm6; pxor %%xmm7,%%xmm7; fninit; fldz; fstp %%st(0)"
                 ::: "cc");   // (this 32-bit build keeps nothing of its own in those registers)
#endif
    cis_store_u64(&g_last_update_tick, GetTickCount64());
    int source = 0;
    int level = take_noise(&source);
    if (!level) return;
    if (game_make_noise(manager, level)) {
        g_last_level = level;
        g_last_source = source;
        InterlockedIncrement(&g_heard);
    }
}

// ------------------------------------------------------------------------------------------------
// start-up
// ------------------------------------------------------------------------------------------------
static bool file_sha256(const wchar_t* path, uint8_t out[32]) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    static const DWORD BUF_SZ = 64 * 1024;
    uint8_t* buf = (uint8_t*)HeapAlloc(GetProcessHeap(), 0, BUF_SZ);
    bool ok = buf != nullptr &&
              BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0;
    DWORD got = 0;
    while (ok && ReadFile(f, buf, BUF_SZ, &got, nullptr) && got) ok = BCryptHashData(h, buf, got, 0) == 0;
    ok = ok && BCryptFinishHash(h, out, 32, 0) == 0;
    if (buf) HeapFree(GetProcessHeap(), 0, buf);
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    return ok;
}

[[maybe_unused]] static DWORD WINAPI start_thread(void*);

[[maybe_unused]] static void start() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wcscpy(g_game_dir, exe);
    wchar_t* slash = wcsrchr(g_game_dir, L'\\');
    if (slash) *slash = 0;
    const wchar_t* base = slash ? slash + 1 : exe;
    if (_wcsicmp(base, L"AI.exe") != 0) return;  // only ever inside the game
    // Do no file I/O, log rotation, or crypto inside DllMain (under the OS loader lock):
    // hand all of that to start_thread and close its handle immediately.
    HANDLE th = CreateThread(nullptr, 0, start_thread, nullptr, 0, nullptr);
    if (th) CloseHandle(th);
}

static DWORD WINAPI start_thread(void*) {
    // keep the log small: start it afresh once it passes 256 KB
    wchar_t log[MAX_PATH];
    swprintf(log, MAX_PATH, L"%ls\\real_xeno_hook.log", g_game_dir);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(log, GetFileExInfoStandard, &fa) && (fa.nFileSizeHigh || fa.nFileSizeLow > 256 * 1024)) DeleteFileW(log);
    hook_log("Real Xeno hook %s loaded", HOOK_VERSION);

    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    uint8_t sha[32];
    if (!file_sha256(exe, sha)) { hook_log("could not read AI.exe: hook off"); return 0; }
    char hex[65];
    for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", sha[i]);
    if (strcmp(hex, GAME_SHA256_HEX) != 0) {
        hook_log("AI.exe is a build this hook was not made for (%s): hook off, the game runs as normal", hex);
        return 0;
    }
    if (!game_install((uintptr_t)GetModuleHandleW(nullptr))) { hook_log("could not attach to the game's AI update: hook off"); return 0; }
    HANDLE hb = CreateThread(nullptr, 0, heartbeat_thread, nullptr, 0, nullptr);
    if (hb) CloseHandle(hb);
    hook_log("attached; waiting for Claude is Listening");
    return 0;
}

#ifdef CIS_TEST
// Test build only: the test program offers its own stand-in for the AI update.
extern volatile LONG cis_test_noises[5];
extern "C" __declspec(dllexport) int cis_test_attach(void* fn) {
    GetCurrentDirectoryW(MAX_PATH, g_game_dir);
    if (!game_install_at((uint8_t*)fn)) return 0;
    HANDLE hb = CreateThread(nullptr, 0, heartbeat_thread, nullptr, 0, nullptr);
    if (hb) CloseHandle(hb);
    return 1;
}
extern "C" __declspec(dllexport) LONG cis_test_count(int level) { return level >= 0 && level < 5 ? cis_test_noises[level] : -1; }
extern "C" __declspec(dllexport) uint64_t cis_test_last_update() { return cis_load_u64(&g_last_update_tick); }
extern "C" __declspec(dllexport) const wchar_t* cis_test_real_xinput() {
    static wchar_t p[MAX_PATH];
    real("XInputGetState");
    p[0] = 0;
    if (g_real) GetModuleFileNameW(g_real, p, MAX_PATH);
    return p;
}
#endif

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_log_cs);
#ifndef CIS_TEST
        start();
#endif
    }
    return TRUE;
}
