#pragma once
#include <cstdint>
#include <time.h>

namespace lpipe {
namespace sync {

// Spinlock on a uint32_t in shared memory (value 0 = unlocked, 1 = locked)
bool TryLock(uint32_t* lock);
bool Lock(uint32_t* lock, uint32_t max_spins = 100000);
void Unlock(uint32_t* lock);

// Per-record state machine
bool IsReady(const uint32_t* sync);          // == 2
void MarkWriting(uint32_t* sync);            // store 1
void MarkReady(uint32_t* sync);              // store 2
void MarkEmpty(uint32_t* sync);              // store 0

// Wait until a record is empty, then atomically mark it as writing.
// Returns false if max_spins exceeded (backpressure / full buffer).
bool WaitUntilEmptyAndLock(uint32_t* sync, uint32_t max_spins = 100000);

inline uint64_t NowNs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

} // namespace sync
} // namespace lpipe
