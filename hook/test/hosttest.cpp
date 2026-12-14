// Runs on real Windows: loads the hook (test build) the way the game would, as xinput1_3.dll, and
// checks pass-through, the detour, register preservation and the link to Claude is Listening.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../listener/src/shared.h"

// resolved against our xinput1_3.dll, by number, as the game does
extern "C" DWORD WINAPI XInputGetState(DWORD, void*);
extern "C" DWORD WINAPI XInputSetState(DWORD, void*);
extern "C" DWORD WINAPI XInputGetCapabilities(DWORD, DWORD, void*);

// A stand-in for the game's AI update, starting with the same 7 bytes (sub esp,1Ch / push ebx /
// push esi / mov esi,ecx), that counts calls in this->counter and leaves every register as it was.
extern "C" void fake_update();
asm(".text\n"
    ".globl _fake_update\n"
    "_fake_update:\n"
    "  .byte 0x83, 0xec, 0x1c\n"    /* sub esp,1Ch  (the game's exact encoding) */
    "  .byte 0x53, 0x56\n"          /* push ebx / push esi */
    "  .byte 0x8b, 0xf1\n"          /* mov esi,ecx  (GAS would pick 89 ce) */
    "  movl (%esi), %eax\n"
    "  incl %eax\n"
    "  movl %eax, (%esi)\n"
    "  popl %esi\n"
    "  popl %ebx\n"
    "  addl $0x1c, %esp\n"
    "  ret\n");

struct Obj { int counter; };
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } else { printf("ok   "); printf(__VA_ARGS__); printf("\n"); } } while (0)

// thiscall the stand-in with known values in the callee-saved registers, and report what came back
static int call_update(Obj* o, uint32_t out[4]) {
    uint32_t b, s, d, p;
    void* fn = (void*)fake_update;  // in EDX, the one register this sequence never sets
    Obj* self = o;                  // in ECX, as thiscall wants
    asm volatile(
        "pushl %%ebp\n"
        "movl $0x11111111, %%ebx\n"
        "movl $0x22222222, %%esi\n"
        "movl $0x33333333, %%edi\n"
        "movl $0x44444444, %%ebp\n"
        "call *%%edx\n"
        "movl %%ebp, %%eax\n"
        "popl %%ebp\n"
        : "=&b"(b), "=&S"(s), "=&D"(d), "=&a"(p), "+d"(fn), "+c"(self)
        :
        : "memory", "cc");
    out[0] = b; out[1] = s; out[2] = d; out[3] = p;
    return o->counter;
}

// The same call with known values in all eight SSE registers; reports how many came back changed.
static int call_update_sse(Obj* o) {
    alignas(16) static uint8_t in[8][16], out[8][16];
    for (int r = 0; r < 8; r++) for (int b = 0; b < 16; b++) in[r][b] = (uint8_t)(0xA0 + r * 16 + b);
    void* fn = (void*)fake_update;
    Obj* self = o;
    uint8_t* pin = &in[0][0];
    uint8_t* pout = &out[0][0];
    asm volatile(
        "movdqa 0(%%eax), %%xmm0\n  movdqa 16(%%eax), %%xmm1\n  movdqa 32(%%eax), %%xmm2\n  movdqa 48(%%eax), %%xmm3\n"
        "movdqa 64(%%eax), %%xmm4\n movdqa 80(%%eax), %%xmm5\n  movdqa 96(%%eax), %%xmm6\n  movdqa 112(%%eax), %%xmm7\n"
        "call *%%edx\n"                 // the stand-in keeps EBX (where the out pointer is), as the game's code would
        "movdqa %%xmm0, 0(%%ebx)\n  movdqa %%xmm1, 16(%%ebx)\n  movdqa %%xmm2, 32(%%ebx)\n  movdqa %%xmm3, 48(%%ebx)\n"
        "movdqa %%xmm4, 64(%%ebx)\n movdqa %%xmm5, 80(%%ebx)\n  movdqa %%xmm6, 96(%%ebx)\n  movdqa %%xmm7, 112(%%ebx)\n"
        : "+a"(pin), "+b"(pout), "+d"(fn), "+c"(self)
        :
        : "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "memory", "cc");
    int changed = 0;
    for (int r = 0; r < 8; r++) if (memcmp(in[r], out[r], 16) != 0) changed++;
    return changed;
}

// --race: other threads call the stand-in flat out while the hook attaches to it, as the game's
// threads might be doing at the moment of attaching. Run before anything else is attached.
static volatile LONG g_race_run = 1;
static volatile LONG g_race_calls = 0;
static DWORD WINAPI race_thread(void*) {
    Obj o = {0};
    uint32_t regs[4];
    while (g_race_run) {
        call_update(&o, regs);
        InterlockedIncrement(&g_race_calls);
    }
    return 0;
}
static int race(HMODULE h) {
    auto attach = (int (*)(void*))GetProcAddress(h, "cis_test_attach");
    if (!attach) { printf("needs the test build of the hook\n"); return 3; }
    HANDLE th[3];
    for (HANDLE& t : th) t = CreateThread(nullptr, 0, race_thread, nullptr, 0, nullptr);
    Sleep(200);
    LONG before = g_race_calls;
    int ok = attach((void*)fake_update);
    Sleep(500);
    LONG after = g_race_calls;
    g_race_run = 0;
    WaitForMultipleObjects(3, th, TRUE, 5000);
    printf("%s  attached while 3 threads were calling the stand-in (%ld calls before, %ld after, no crash)\n",
           (ok && after > before) ? "ok  " : "FAIL", (long)before, (long)(after - before));
    return (ok && after > before) ? 0 : 1;
}

// --e2e N: play the game's part only, next to the real Claude is Listening, for N seconds
static int e2e(HMODULE h, int seconds) {
    auto attach = (int (*)(void*))GetProcAddress(h, "cis_test_attach");
    auto count = (LONG (*)(int))GetProcAddress(h, "cis_test_count");
    Obj o = {0};
    uint32_t regs[4];
    if (!attach || !attach((void*)fake_update)) { printf("could not attach\n"); return 1; }
    HANDLE map = nullptr;
    CisShared* s = nullptr;
    for (int t = 0; t < seconds * 60; t++) {
        call_update(&o, regs);
        Sleep(16);
        if (!s && (map = OpenFileMappingW(FILE_MAP_READ, FALSE, CIS_SHARED_NAME)))
            s = (CisShared*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(CisShared));
        if (t % 60 == 59 && s)
            printf("t=%2ds listener alive %s, muted %d, hook state %d, noises published %lld, used by the game: soft %ld talking %ld loud %ld shout %ld\n",
                   (t + 1) / 60, (s->heartbeat && GetTickCount64() - s->heartbeat < 2000) ? "yes" : "no", s->muted, s->hook_state,
                   (long long)(s->seq / 2), count(1), count(2), count(3), count(4));
    }
    if (!s) { printf("Claude is Listening was not running\n"); return 1; }
    return 0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    HMODULE h = GetModuleHandleW(L"xinput1_3.dll");
    if (argc > 2 && !strcmp(argv[1], "--e2e")) return e2e(h, atoi(argv[2]));
    if (argc > 1 && !strcmp(argv[1], "--race")) return race(h);
    wchar_t me[MAX_PATH];
    GetModuleFileNameW(h, me, MAX_PATH);
    printf("hook loaded from %ls\n", me);
    auto attach = (int (*)(void*))GetProcAddress(h, "cis_test_attach");
    auto count = (LONG (*)(int))GetProcAddress(h, "cis_test_count");
    auto real = (const wchar_t* (*)())GetProcAddress(h, "cis_test_real_xinput");
    if (!attach || !count || !real) {
        // The release hook: it has no test doors. Stay alive long enough for it to check this
        // program against the game's fingerprint and write its verdict to the log.
        printf("this is the release hook (no test exports): waiting 3 s for its verdict in real_xeno_hook.log\n");
        Sleep(3000);
        return 3;
    }
    CHECK(true, "test build exports present");

    // 1. controller calls pass through to Windows' own XInput
    BYTE state[16];
    DWORD r = XInputGetState(0, state);
    CHECK(r == ERROR_SUCCESS || r == ERROR_DEVICE_NOT_CONNECTED, "XInputGetState answered %lu", (unsigned long)r);
    WORD vib[2] = {0, 0};
    BYTE caps[32];
    DWORD r2 = XInputSetState(0, vib), r3 = XInputGetCapabilities(0, 0, caps);
    CHECK((r2 == ERROR_SUCCESS || r2 == ERROR_DEVICE_NOT_CONNECTED) && r3 == r2 && r == r2,
          "XInputSetState and XInputGetCapabilities agree with it (%lu, %lu)", (unsigned long)r2, (unsigned long)r3);
    CHECK(XInputGetState(7, state) == ERROR_BAD_ARGUMENTS, "a bad controller number is refused by the real XInput, through the hook");
    const wchar_t* rp = real();
    wchar_t me_dir[MAX_PATH];
    wcscpy(me_dir, me);
    *wcsrchr(me_dir, L'\\') = 0;
    CHECK(rp && *rp && _wcsnicmp(rp, me_dir, wcslen(me_dir)) != 0 && _wcsicmp(wcsrchr(rp, L'\\'), L"\\xinput1_3.dll") >= 0,
          "real XInput is Windows' own copy: %ls", rp ? rp : L"(none)");

    // 2. the detour: the stand-in still works, registers survive, and the hook sees every call
    Obj o = {0};
    uint32_t regs[4];
    call_update(&o, regs);
    CHECK(o.counter == 1, "stand-in ran before attaching");
    CHECK(attach((void*)fake_update) == 1, "attached to the stand-in");
    int bad = 0;
    for (int i = 0; i < 1000; i++) {
        call_update(&o, regs);
        if (regs[0] != 0x11111111 || regs[1] != 0x22222222 || regs[2] != 0x33333333 || regs[3] != 0x44444444) bad++;
    }
    CHECK(o.counter == 1001, "stand-in ran 1000 more times through the detour (counter %d)", o.counter);
    CHECK(bad == 0, "ebx/esi/edi/ebp preserved on every call (%d bad)", bad);
    CHECK(call_update_sse(&o) == 0, "all eight SSE registers come back as the game left them (the hook tramples them on purpose in this build)");

    // 3. the link: play Claude is Listening's part
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(CisShared), CIS_SHARED_NAME);
    CisShared* s = (CisShared*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(CisShared));
    ZeroMemory(s, sizeof *s);
    s->version = CIS_SHARED_VERSION;
    s->size = sizeof *s;
    s->magic = CIS_SHARED_MAGIC;
    // the detector's own hand-over code (shared.h), so this tests what ships
    auto publish = [&](int level) { return cis_publish(s, level, CIS_SRC_MIC, 0.0f, GetTickCount64()); };
    auto pump = [&](int ms) { for (int t = 0; t < ms; t += 16) { s->heartbeat = GetTickCount64(); call_update(&o, regs); Sleep(16); } };
    publish(4);                       // said before the hook linked: must be ignored
    s->heartbeat = GetTickCount64();
    pump(800);                        // the hook links within ~250 ms
    CHECK(s->hook_heartbeat != 0 && s->hook_state == 2, "hook linked and reports it is in a level (state %d)", s->hook_state);
    CHECK(count(4) == 0, "a noise made before the game was listening was ignored");
    publish(2); pump(100);
    CHECK(count(2) == 1, "a talking-level noise reached the game");
    pump(200);
    CHECK(count(2) == 1, "and only once");
    publish(3); publish(4); pump(100);
    CHECK(count(4) == 1 && count(3) == 0, "two noises at once, the louder one second: the louder one counts");
    bool first = publish(4), second = publish(1);
    pump(100);
    CHECK(first && !second && count(4) == 2 && count(1) == 0, "two noises at once, the louder one first: it is not written over by the quieter one");
    CHECK(publish(1), "once the game has taken a noise, the next is written whatever its level");
    pump(100);
    CHECK(count(1) == 1, "and reaches the game");
    publish(2);
    CHECK(!publish(2), "a second noise of the same level, before the first is taken, is the same noise");
    pump(100);
    CHECK(count(2) == 2, "and counts once");
    s->muted = 1; publish(4); pump(100);
    CHECK(count(4) == 2, "nothing while muted");
    s->muted = 0; pump(50);
    publish(1); s->heartbeat = GetTickCount64() - 5000;
    for (int i = 0; i < 6; i++) { call_update(&o, regs); Sleep(16); }
    CHECK(count(1) == 1, "nothing while Claude is Listening is not running (no heartbeat)");
    s->heartbeat = GetTickCount64();
    publish(1);
    s->noise_tick = GetTickCount64() - 2000;      // the game was paused and catches up later
    pump(100);
    CHECK(count(1) == 1, "an old noise is dropped, not replayed");
    publish(4);
    s->noise_tick = GetTickCount64() - 2000;      // a shout nobody took, long ago
    CHECK(publish(1), "an old noise that was never taken does not hold back a new one");
    pump(100);
    CHECK(count(1) == 2 && count(4) == 2, "and the new one counts");
    // half-written: the count is odd while the detector is mid-write, and the hook must wait
    InterlockedIncrement64((volatile LONG64*)&s->seq);
    s->level = 3; s->source = CIS_SRC_DISCORD; s->noise_tick = GetTickCount64();
    pump(100);
    CHECK(count(3) == 0, "a half-written noise is left alone");
    s->noise_tick = GetTickCount64();
    InterlockedIncrement64((volatile LONG64*)&s->seq);
    pump(100);
    CHECK(count(3) == 1, "and taken once it is whole");
    // the detector's clock reading can be a few ms ahead of the one the hook takes
    publish(2);
    s->noise_tick = GetTickCount64() + 40;
    s->heartbeat = GetTickCount64() + 40;
    for (int i = 0; i < 3; i++) { call_update(&o, regs); Sleep(5); }
    CHECK(count(2) == 3, "a noise stamped a moment in the future is taken, not thrown away as ancient");
    pump(600);
    CHECK(s->hook_heard == 8, "hook reports %d noises passed on", s->hook_heard);
    Sleep(2600);
    CHECK(s->hook_state == 1, "with no AI update for 2 s the hook says it is waiting for a level (state %d)", s->hook_state);

    printf(fails ? "\n%d FAILED\n" : "\nall hook tests passed\n", fails);
    return fails ? 1 : 0;
}
