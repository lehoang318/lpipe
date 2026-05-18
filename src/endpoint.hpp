#pragma once

// ==========================================================================
// Signal Safety Notes
//
// The Endpoint uses lock-free SPSC circular buffers. Signal delivery during
// a write() or read() on any attribute is safe from a data-structure
// perspective:
//
//   - write() writes user data, then issues a release fence, then advances
//     write_index. If a signal (or crash) occurs between the data write and
//     the write_index advance, the slot remains in a "written but unrevealed"
//     state — the receiver will never see it. This is safe.
//
//   - write() maintains next_counter solely in the Endpoint's local
//     AttributeState; it is never stored in shared memory. Signal safety
//     is therefore unaffected by this field — there is no shared state to
//     corrupt or leave in an inconsistent view.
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
// The prior ready_flag has been removed (see architecture.md §5.1), which
// eliminates one class of mid-write corruption.
// ==========================================================================

#include "lpipe/common.hpp"
#include "shm.hpp"
#include "circular_buffer.hpp"
#include "lpipe/error.hpp"
#include "internal_types.hpp"

#include <cassert>
#include <vector>
#include <stdexcept>
#include <cstring>
#include <thread>
#include <cerrno>
#include <unistd.h>
#include <unordered_map>
#include <string>
#include <memory>

namespace lpipe {
namespace internal {

class Endpoint {
public:
    // defs:   array of AttributeDef, one per attribute.
    // count:  number of attributes.
    // role:   single Role for ALL attributes (Provider or Consumer).
    // shm_name: e.g., "/lpipe_myapp"
    //
    // Shm creation logic:
    //   If role == Provider:
    //     - Uses ShmRegion::Mode::CreateOrOpen.
    //     - On fresh create: writes ShmHeader (magic, version, count,
    //       total_size, provider_pid=getpid()), AttributeDesc entries,
    //       initializes AttributeMeta for ALL attributes.
    //     - On resume (prior crash): validates ShmHeader, does NOT zero region.
    //   If role == Consumer:
    //     - Uses ShmRegion::Mode::OpenOnly (retries if shm not yet created).
    //     - Validates ShmHeader and AttributeDesc entries against defs.
    //
    // Per-attribute initialization:
    //   Provider:
    //     - Acquires a single config-level fcntl write-lock on ShmHeader range.
    //     - For all attributes: sets next_counter = 0 (write side),
    //       expected_counter = 0, last_seen_session_id = UINT64_MAX (read side).
    //     - On resume: increments session_id on all attributes.
    //   Consumer:
    //     - For all attributes: sets expected_counter = 0,
    //       last_seen_session_id = UINT64_MAX.
    Endpoint(const AttributeDef* defs, uint32_t count,
             Role role, const char* shm_name);

    ~Endpoint();

    Endpoint(Endpoint&&) = default;
    Endpoint& operator=(Endpoint&&) = default;

    // Write a record to attribute #index.
    // Only valid if role_ == Role::Provider. Returns Error::AccessDenied otherwise.
    // Bounds-checked: throws std::out_of_range if index >= count_.
    template<typename T>
    Error write(uint32_t index, const T& data);

    // Rvalue write overload — SFINAE-constrained to avoid shadowing const T&
    template<typename T>
    std::enable_if_t<!std::is_lvalue_reference_v<T>, Error>
    write(uint32_t index, T&& data);

    // Read a record from attribute #index.
    // Valid for both Provider and Consumer (Provider can also read).
    // Bounds-checked: throws std::out_of_range if index >= count_.
    // On session_id change (Provider restart), auto-resets expected_counter to 0.
    template<typename T>
    Error read(uint32_t index, T& data,
               uint64_t* out_timestamp_ns = nullptr,
               uint8_t*  out_counter = nullptr);

    // Query role (no index — single role for the entire endpoint).
    Role     role() const noexcept;
    uint32_t count() const noexcept;
    const ShmHeader* header() const;

    // Name-based write (null/empty name → Error::InvalidArg)
    template<typename T>
    Error write_by_name(const char* name, const T& data);

    // Rvalue write_by_name overload — SFINAE-constrained
    template<typename T>
    std::enable_if_t<!std::is_lvalue_reference_v<T>, Error>
    write_by_name(const char* name, T&& data);

    // Name-based read (null/empty name → Error::InvalidArg)
    template<typename T>
    Error read_by_name(const char* name, T& data,
                       uint64_t* out_timestamp_ns = nullptr,
                       uint8_t*  out_counter = nullptr);

    // Name lookup — returns UINT32_MAX if not found (does not throw)
    uint32_t index_of(const char* name) const;

    // Smart pointer read — returns std::unique_ptr<T> (nullptr on error).
    // Throws std::out_of_range if index >= count_.
    template<typename T>
    std::unique_ptr<T> read_ptr(uint32_t index,
                                 uint64_t* out_timestamp_ns = nullptr,
                                 uint8_t*  out_counter = nullptr);

    // Smart pointer read with discriminated error.
    // Never throws; sets *out_err and returns nullptr on error.
    template<typename T>
    std::unique_ptr<T> read_ptr(uint32_t index, Error* out_err,
                                 uint64_t* out_timestamp_ns = nullptr,
                                 uint8_t*  out_counter = nullptr);

    // Name-based smart pointer read (nullptr on invalid/unknown name)
    template<typename T>
    std::unique_ptr<T> read_ptr_by_name(const char* name,
                                         uint64_t* out_timestamp_ns = nullptr,
                                         uint8_t*  out_counter = nullptr);

    // Name-based smart pointer read with discriminated error
    template<typename T>
    std::unique_ptr<T> read_ptr_by_name(const char* name, Error* out_err,
                                         uint64_t* out_timestamp_ns = nullptr,
                                         uint8_t*  out_counter = nullptr);

private:
    // Per-attribute runtime state.
    struct AttributeState {
        uint8_t*        buffer_base;        // pointer to slot 0 in shm
        AttributeMeta*  meta;               // pointer to AttributeMeta in shm
        uint32_t        max_records;
        uint32_t        record_size;
        uint8_t         next_counter;       // meaningful when role_ == Provider
        uint8_t         expected_counter;   // meaningful for read (BOTH Provider and Consumer)
        uint64_t        last_seen_session_id; // for read: detect Provider restart (BOTH Provider and Consumer)
    };

    // Compute total shared memory size required for given attribute defs.
    static uint64_t compute_total_size(const AttributeDef* defs, uint32_t count);

    // Compute per-attribute offsets and store offets in provided arrays.
    // Returns total size.
    static uint64_t compute_offsets(const AttributeDef* defs, uint32_t count,
                                    uint64_t* out_buffer_offsets,
                                    uint64_t* out_meta_offsets);

    ShmRegion                     shm_;
    std::vector<AttributeState>   attributes_;
    uint32_t                      count_;
    Role                          role_;         // single role for entire config
    std::unordered_map<std::string, uint32_t> name_to_index_;
};

// ============================================================================
// Template implementations (must be in header for implicit instantiation)
// ============================================================================

template<typename T>
Error Endpoint::write(uint32_t index, const T& data) {
    if (index >= count_) {
        throw std::out_of_range(
            "write: attribute index " + std::to_string(index) +
            " out of bounds (count=" + std::to_string(count_) + ")");
    }

    // Access check: only Provider can write
    if (role_ != Role::Provider) {
        return Error::AccessDenied;
    }

    auto& state = attributes_[index];
    TypedCircularBuffer<T> buffer(state.buffer_base, state.meta,
                                   state.max_records, state.record_size);
    (void)buffer.try_push(data, state.next_counter);  // always succeeds in losing mode
    return Error::Ok;
}

// Rvalue write overload — SFINAE-constrained to avoid shadowing const T&
template<typename T>
std::enable_if_t<!std::is_lvalue_reference_v<T>, Error>
Endpoint::write(uint32_t index, T&& data) {
    return write(index, static_cast<const T&>(data));
}

template<typename T>
Error Endpoint::read(uint32_t index, T& data,
                      uint64_t* out_timestamp_ns, uint8_t* out_counter) {
    if (index >= count_) {
        throw std::out_of_range(
            "read: attribute index " + std::to_string(index) +
            " out of bounds (count=" + std::to_string(count_) + ")");
    }

    auto& state = attributes_[index];
    // No role check — both Provider and Consumer can read.

    // Detect Provider restart: check per-attribute session_id with acquire
    uint64_t current_session = state.meta->session_id.load(std::memory_order_acquire);

    // Lazy init: capture current session_id on first read() call
    if (state.last_seen_session_id == UINT64_MAX) {
        state.last_seen_session_id = current_session;
    }

    if (current_session != state.last_seen_session_id) {
        // Provider restarted — reset expected counter.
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

template<typename T>
Error Endpoint::write_by_name(const char* name, const T& data) {
    if (!name || name[0] == '\0') {
        return Error::InvalidArg;
    }
    uint32_t idx = index_of(name);
    if (idx == UINT32_MAX) {
        return Error::InvalidArg;
    }
    return write(idx, data);
}

// Rvalue write_by_name overload — SFINAE-constrained
template<typename T>
std::enable_if_t<!std::is_lvalue_reference_v<T>, Error>
Endpoint::write_by_name(const char* name, T&& data) {
    return write_by_name(name, static_cast<const T&>(data));
}

template<typename T>
Error Endpoint::read_by_name(const char* name, T& data,
                              uint64_t* out_timestamp_ns, uint8_t* out_counter) {
    if (!name || name[0] == '\0') {
        return Error::InvalidArg;
    }
    uint32_t idx = index_of(name);
    if (idx == UINT32_MAX) {
        return Error::InvalidArg;
    }
    return read(idx, data, out_timestamp_ns, out_counter);
}

// ============================================================================
// Smart pointer read — returns std::unique_ptr<T> (nullptr on error)
// ============================================================================

template<typename T>
std::unique_ptr<T> Endpoint::read_ptr(uint32_t index,
                                       uint64_t* out_timestamp_ns,
                                       uint8_t* out_counter) {
    if (index >= count_) {
        throw std::out_of_range(
            "read_ptr: attribute index " + std::to_string(index) +
            " out of bounds (count=" + std::to_string(count_) + ")");
    }
    auto result = std::make_unique<T>();
    std::memset(result.get(), 0, sizeof(T));
    Error err = read(index, *result, out_timestamp_ns, out_counter);
    if (err != Error::Ok) {
        return nullptr;
    }
    return result;
}

template<typename T>
std::unique_ptr<T> Endpoint::read_ptr(uint32_t index, Error* out_err,
                                       uint64_t* out_timestamp_ns,
                                       uint8_t* out_counter) {
    if (out_err) *out_err = Error::Ok;
    if (index >= count_) {
        if (out_err) *out_err = Error::InvalidArg;
        return nullptr;
    }
    auto result = std::make_unique<T>();
    std::memset(result.get(), 0, sizeof(T));
    Error err = read(index, *result, out_timestamp_ns, out_counter);
    if (out_err) *out_err = err;
    if (err != Error::Ok) {
        return nullptr;
    }
    return result;
}

template<typename T>
std::unique_ptr<T> Endpoint::read_ptr_by_name(const char* name,
                                               uint64_t* out_timestamp_ns,
                                               uint8_t* out_counter) {
    if (!name || name[0] == '\0') {
        return nullptr;
    }
    uint32_t idx = index_of(name);
    if (idx == UINT32_MAX) {
        return nullptr;
    }
    return read_ptr<T>(idx, out_timestamp_ns, out_counter);
}

template<typename T>
std::unique_ptr<T> Endpoint::read_ptr_by_name(const char* name, Error* out_err,
                                               uint64_t* out_timestamp_ns,
                                               uint8_t* out_counter) {
    if (out_err) *out_err = Error::Ok;
    if (!name || name[0] == '\0') {
        if (out_err) *out_err = Error::InvalidArg;
        return nullptr;
    }
    uint32_t idx = index_of(name);
    if (idx == UINT32_MAX) {
        if (out_err) *out_err = Error::InvalidArg;
        return nullptr;
    }
    return read_ptr<T>(idx, out_err, out_timestamp_ns, out_counter);
}

} // namespace internal
} // namespace lpipe
