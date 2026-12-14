// What Claude is Listening tells the game hook. A few numbers in shared memory, nothing else:
// no audio ever crosses here.
#pragma once
#include <stdint.h>

// The revision of the whole package (mod installer, detector and hook carry the same one).
// Keep in step with VERSION and REVISION_NAME in real_xeno.py; build.sh checks it.
#define CIS_REVISION "2.0.0"
#define CIS_REVISION_NAME "Hush"

// The name and the version change together whenever the layout does, so a detector and a hook from
// different revisions never read each other's memory wrongly: they simply do not link.
#define CIS_SHARED_NAME L"Local\\RealXeno.Noise.v2"
#define CIS_SHARED_MAGIC 0x45534F4E53494343ull  /* "CCISNOSE" */
#define CIS_SHARED_VERSION 2
// A noise the game has not taken within this long is too old to use (the game was paused or loading).
#define CIS_STALE_MS 500

enum CisSource { CIS_SRC_NONE = 0, CIS_SRC_MIC = 1, CIS_SRC_DISCORD = 2 };

#pragma pack(push, 8)
typedef struct CisShared {
    uint64_t magic;
    uint32_t version;
    uint32_t size;
    // Written by the detector. `seq` goes up by one before the fields are written (so it is odd
    // while they are changing) and by one more after (even: the fields are whole). To read: read
    // seq, the fields, then seq again; use the fields only if seq was even and the same both times.
    // A new noise is a seq you have not seen before.
    volatile int64_t seq;
    volatile int32_t level;        // cis::Level of the latest noise (1..4)
    volatile int32_t source;       // CisSource
    volatile float rel_db;         // how far above your normal voice it was
    volatile int32_t muted;        // 1 while muted with the hotkey: the hook must do nothing
    volatile uint64_t heartbeat;   // GetTickCount64() of the detector, about every 100 ms
    volatile uint64_t noise_tick;  // GetTickCount64() when the latest noise was written
    // Written by the hook, so the detector can show that the game is listening.
    volatile uint64_t hook_heartbeat;
    volatile int32_t hook_state;   // 0 not loaded, 1 waiting for a level, 2 in a level and listening
    volatile int32_t hook_heard;   // how many noises the hook has passed to the game
    volatile int64_t hook_seen_seq; // the `seq` of the last noise the hook took or threw away
} CisShared;
#pragma pack(pop)

// The detector is 64-bit and the hook is 32-bit: the layout must be the same in both.
#include <stddef.h>
static_assert(sizeof(CisShared) == 80, "CisShared size");
static_assert(offsetof(CisShared, seq) == 16 && offsetof(CisShared, heartbeat) == 40 &&
              offsetof(CisShared, noise_tick) == 48 && offsetof(CisShared, hook_heartbeat) == 56 &&
              offsetof(CisShared, hook_heard) == 68 && offsetof(CisShared, hook_seen_seq) == 72, "CisShared layout");

#ifdef _WIN32
#include <windows.h>
// Atomic 64-bit load/store helpers: on 32-bit x86 (hook.cpp / hosttest.cpp), plain volatile
// int64_t/uint64_t accesses compile to two 32-bit instructions and can tear across a 32-bit
// boundary (such as GetTickCount64() every 49.7 days).
static inline int64_t cis_load64(const volatile int64_t* p) {
    return (int64_t)InterlockedCompareExchange64((volatile LONG64*)p, 0, 0);
}
static inline uint64_t cis_load_u64(const volatile uint64_t* p) {
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64*)p, 0, 0);
}
static inline void cis_store_u64(volatile uint64_t* p, uint64_t v) {
    InterlockedExchange64((volatile LONG64*)p, (LONG64)v);
}

// The detector's half of the hand-over, here so that the tests run the very same code.
// The game takes one noise per AI update, and the microphone and Discord report independently, so
// two noises can arrive between two updates. If the one before has not been taken yet, is still
// fresh enough to be taken, and is at least as loud, the new one is NOT written over it: the louder
// noise is the one the alien should get. A louder one always replaces a quieter one.
// One writer at a time (the detector holds a lock). Returns true if this noise was written.
static inline bool cis_publish(CisShared* s, int level, int source, float rel_db, uint64_t now) {
    int64_t cur = cis_load64(&s->seq);
    bool waiting = cur != 0 && cis_load64(&s->hook_seen_seq) != cur &&
                   (int64_t)(now - cis_load_u64(&s->noise_tick)) < CIS_STALE_MS;
    if (waiting && s->level >= level) return false;
    InterlockedIncrement64((volatile LONG64*)&s->seq);   // odd: being written
    s->level = level;
    s->source = source;
    s->rel_db = rel_db;
    cis_store_u64(&s->noise_tick, now);
    MemoryBarrier();
    InterlockedIncrement64((volatile LONG64*)&s->seq);   // even: whole
    return true;
}
#endif
