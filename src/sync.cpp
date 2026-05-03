#include "lpipe/sync.hpp"
#include <sched.h>

namespace lpipe {
namespace sync {

bool TryLock(uint32_t* lock) {
    uint32_t expected = 0;
    return __atomic_compare_exchange_n(lock, &expected, 1, false,
                                       __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
}

bool Lock(uint32_t* lock, uint32_t max_spins) {
    uint32_t spin_count = 1;
    while (!TryLock(lock)) {
        if (spin_count >= max_spins) {
            return false;
        }
        ++spin_count;
        if (spin_count % 1000 == 0) {
            sched_yield();
        }
    }
    return true;
}

void Unlock(uint32_t* lock) {
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
}

bool IsReady(const uint32_t* sync_val) {
    return __atomic_load_n(sync_val, __ATOMIC_ACQUIRE) == 2;
}

void MarkWriting(uint32_t* sync_val) {
    __atomic_store_n(sync_val, 1, __ATOMIC_SEQ_CST);
}

void MarkReady(uint32_t* sync_val) {
    __atomic_store_n(sync_val, 2, __ATOMIC_RELEASE);
}

void MarkEmpty(uint32_t* sync_val) {
    __atomic_store_n(sync_val, 0, __ATOMIC_RELEASE);
}

bool WaitUntilEmptyAndLock(uint32_t* sync_val, uint32_t max_spins) {
    uint32_t spin_count = 1;
    for (;;) {
        uint32_t state = __atomic_load_n(sync_val, __ATOMIC_RELAXED);
        if (state == 0) {
            if (TryLock(sync_val)) {
                return true;
            }
        }
        if (spin_count >= max_spins) {
            return false;
        }
        ++spin_count;
        if (spin_count % 1000 == 0) {
            sched_yield();
        }
    }
}

} // namespace sync
} // namespace lpipe
