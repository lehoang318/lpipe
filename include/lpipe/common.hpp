#pragma once

#include <cstdint>
#include <cstddef>
#include <atomic>
#include <type_traits>

namespace lpipe {

// Description of an attribute known at compile-time (from generated code)
struct AttributeDef {
    const char* name;
    uint32_t    max_records;
    uint32_t    record_size;
    uint32_t    record_align;
};

// Auto-configured service descriptor emitted by code generator.
// Bundles the shm name, attribute definitions, count, and total size
// into a single constexpr struct for use with Provider and Consumer.
struct ServiceConfig {
    const char*          shm_name;       // e.g., "/lpipe_hvac"
    const AttributeDef*  defs;           // attribute definitions
    uint32_t             count;          // number of attributes
    uint64_t             total_size;     // total shared memory size
};

// Lock-free assertions — build must fail if atomics are not lock-free
static_assert(std::atomic<uint32_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint32_t>");
static_assert(std::atomic<uint64_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint64_t>");
static_assert(std::atomic<uint8_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint8_t>");

} // namespace lpipe
