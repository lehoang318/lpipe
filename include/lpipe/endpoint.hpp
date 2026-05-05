#pragma once

// ==========================================================================
// Signal Safety Notes
//
// The Endpoint uses lock-free SPSC circular buffers. Signal delivery during
// a write() or read() on any interface is safe from a data-structure
// perspective:
//
//   - write() writes user data, then issues a release fence, then advances
//     write_index. If a signal (or crash) occurs between the data write and
//     the write_index advance, the slot remains in a "written but unrevealed"
//     state — the receiver will never see it. This is safe.
//
//   - write() stores next_counter BEFORE the release fence. If a signal
//     occurs after the fence but before the next instruction, write_index
//     has been advanced but next_counter may not yet reflect the latest
//     counter. On the next write(), next_counter is restored from the local
//     counter state, not from shared memory, so this is safe.
//
//   - read() loads write_index with acquire, which guarantees visibility of
//     all prior sender stores. If a signal occurs during memcpy of user data,
//     the receiver may get partial data. The counter check happens before
//     memcpy, so partially-copied data will be detected on retry.
//
// RECOMMENDATION: Install signal handlers that set a global volatile flag
// rather than calling _exit() or longjmp() from the handler. The Endpoint
// destructor handles shm_unlink. If your process must terminate immediately
// in a signal handler, consider calling _exit() — the kernel will close all
// fds (releasing fcntl locks) and the other process will detect the sender
// restart via session_id.
//
// The prior ready_flag has been removed (see architecture.md §5.7), which
// eliminates one class of mid-write corruption.
// ==========================================================================

#include "lpipe/common.hpp"
#include "lpipe/shm.hpp"
#include "lpipe/circular_buffer.hpp"
#include "lpipe/error.hpp"

#include <cassert>
#include <vector>
#include <stdexcept>
#include <cstring>
#include <thread>
#include <cerrno>
#include <unistd.h>

namespace lpipe {

class Endpoint {
public:
    // configs: array of InterfaceConfig, one per interface.
    // count:   number of interfaces.
    // shm_name: e.g., "/lpipe_myapp"
    //
    // Shm creation logic:
    //   If this Endpoint's role for configs[0] (first interface) is Sender:
    //     - Uses ShmRegion::Mode::CreateOrOpen.
    //     - On fresh create: writes ShmHeader (magic, version, count, total_size,
    //       creator_pid=getpid()), InterfaceDesc entries, initializes InterfaceMeta.
    //     - On resume (prior crash): validates ShmHeader, does NOT zero region.
    //   If this Endpoint's role for configs[0] is Receiver:
    //     - Uses ShmRegion::Mode::OpenOnly (retries if shm not yet created).
    //     - Validates ShmHeader and InterfaceDesc entries against configs.
    //
    // Per-interface initialization:
    //   For each interface i in [0, count):
    //     If configs[i].role == Sender:
    //       - Acquire byte-range fcntl write-lock on InterfaceMeta region.
    //       - Write sender_pid = getpid() into InterfaceMeta.sender_pid.
    //       - Increment InterfaceMeta.session_id (new session).
    //       - next_counter = 0 (session-local counter, always reset).
    //     If configs[i].role == Receiver:
    //       - expected_counter = 0.
    //       - Record last_seen_session_id = InterfaceMeta.session_id.
    Endpoint(const InterfaceConfig* configs, uint32_t count,
             const char* shm_name);

    ~Endpoint();

    // Write a record to interface #index.
    // Only valid if this endpoint's role for this interface is Sender.
    // Bounds-checked: throws std::out_of_range if index >= count_.
    template<typename T>
    Error write(uint32_t index, const T& data);

    // Read a record from interface #index.
    // Only valid if this endpoint's role for this interface is Receiver.
    // Bounds-checked: throws std::out_of_range if index >= count_.
    // On session_id change (sender restart), auto-resets expected_counter to 0.
    template<typename T>
    Error read(uint32_t index, T& data,
               uint64_t* out_timestamp_ns = nullptr,
               uint8_t*  out_counter = nullptr);

    // Query role for a given interface.
    Role     role(uint32_t index) const;
    uint32_t count() const noexcept;
    const ShmHeader* header() const;

private:
    // Per-interface runtime state.
    struct InterfaceState {
        uint8_t*        buffer_base;        // pointer to slot 0 in shm
        InterfaceMeta*  meta;               // pointer to InterfaceMeta in shm
        uint32_t        max_records;
        uint32_t        record_size;
        Role            role;
        uint8_t         next_counter;       // meaningful when role == Sender
        uint8_t         expected_counter;   // meaningful when role == Receiver
        uint64_t        last_seen_session_id; // for Receiver roles: detect sender restart
    };

    // Compute total shared memory size required for given interface configs.
    static uint64_t compute_total_size(const InterfaceConfig* configs, uint32_t count);

    // Compute per-interface offsets and store offets in provided arrays.
    // Returns total size.
    static uint64_t compute_offsets(const InterfaceConfig* configs, uint32_t count,
                                    uint64_t* out_buffer_offsets,
                                    uint64_t* out_meta_offsets);

    ShmRegion                    shm_;
    std::vector<InterfaceState>  interfaces_;
    uint32_t                     count_;
};

// ============================================================================
// Template implementations (must be in header for implicit instantiation)
// ============================================================================

template<typename T>
Error Endpoint::write(uint32_t index, const T& data) {
    if (index >= count_) {
        throw std::out_of_range(
            "write: interface index " + std::to_string(index) +
            " out of bounds (count=" + std::to_string(count_) + ")");
    }

    auto& state = interfaces_[index];
    assert(state.role == Role::Sender && "write() called on non-Sender interface");

    TypedCircularBuffer<T> buffer(state.buffer_base, state.meta,
                                   state.max_records, state.record_size);
    return buffer.try_push(data, state.next_counter);
}

template<typename T>
Error Endpoint::read(uint32_t index, T& data,
                      uint64_t* out_timestamp_ns, uint8_t* out_counter) {
    if (index >= count_) {
        throw std::out_of_range(
            "read: interface index " + std::to_string(index) +
            " out of bounds (count=" + std::to_string(count_) + ")");
    }

    auto& state = interfaces_[index];
    assert(state.role == Role::Receiver && "read() called on non-Receiver interface");

    // Detect sender restart: check per-interface session_id with acquire
    uint64_t current_session = state.meta->session_id.load(std::memory_order_acquire);

    // Lazy init: capture current session_id on first read() call
    if (state.last_seen_session_id == UINT64_MAX) {
        state.last_seen_session_id = current_session;
    }

    if (current_session != state.last_seen_session_id) {
        // Sender restarted — reset expected counter.
        // Counter sequence is session-local; new session starts at counter=1,
        // so receiver resets to 0 (next pop increments to 1).
        state.expected_counter = 0;
        state.last_seen_session_id = current_session;
    }

    TypedCircularBuffer<T> buffer(state.buffer_base, state.meta,
                                   state.max_records, state.record_size);
    return buffer.try_pop(data, state.expected_counter,
                           out_timestamp_ns, out_counter);
}

} // namespace lpipe
