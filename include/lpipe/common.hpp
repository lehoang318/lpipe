#pragma once

#include <cstdint>
#include <cstddef>
#include <atomic>
#include <type_traits>

namespace lpipe {

static constexpr uint32_t LPIPE_MAGIC            = 0x4C504950;  // "LPIP"
static constexpr uint32_t LPIPE_VERSION           = 1;
static constexpr uint32_t LPIPE_MAX_INTERFACES    = 64;
static constexpr uint64_t LPIPE_MAX_BYTES_ATTR    = 65536;       // 64 KiB max for 'bytes' type
static constexpr uint32_t LPIPE_MAX_INTERFACE_NAME = 63;         // leave room for null terminator

enum class Role : uint8_t {
    Sender   = 0,
    Receiver = 1,
};

struct alignas(64) ShmHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t interface_count;
    std::atomic<uint32_t> initialized; // 0=creating, 1=ready (release-store after all descriptors written)
    uint64_t total_size;
    uint32_t creator_pid;         // PID of process that created the shm (sender of first interface)
    uint8_t  _reserved[32];
    // total_size follows initialized (both 4 bytes) to keep sizeof == 64
};
static_assert(sizeof(ShmHeader) == 64, "ShmHeader must be exactly 64 bytes");

struct InterfaceDesc {
    char     name[64];
    uint32_t max_records;
    uint32_t record_size;       // sizeof(RecordHeader) + sizeof(UserStruct) padded
    uint64_t buffer_offset;     // byte offset from shm base to slot 0
    uint64_t meta_offset;       // byte offset from shm base to InterfaceMeta
    uint8_t  _reserved[40];
};
static_assert(sizeof(InterfaceDesc) == 128, "InterfaceDesc must be exactly 128 bytes");

struct RecordHeader {
    uint8_t   record_counter;
    uint8_t   _reserved[7];
    uint64_t  tx_timestamp_ns;
};
static_assert(sizeof(RecordHeader) == 16, "RecordHeader must be exactly 16 bytes");

struct alignas(64) InterfaceMeta {
    std::atomic<uint32_t> write_index;
    std::atomic<uint32_t> read_index;
    std::atomic<uint64_t> session_id;   // per-interface: acquire/release access for sender restart detection
    std::atomic<uint32_t> sender_pid;   // PID of the sender process for THIS interface (0 = none)
    uint8_t               next_counter; // persisted on every push (best-effort, not authoritative across sessions)
    uint8_t               _padding[43];
};
static_assert(sizeof(InterfaceMeta) == 64, "InterfaceMeta must be exactly 64 bytes");

// Description of an interface known at compile-time (from generated code)
struct InterfaceDef {
    const char* name;
    uint32_t    max_records;
    uint32_t    record_size;
    uint32_t    record_align;
};

// Per-interface configuration passed to Endpoint constructor
struct InterfaceConfig {
    InterfaceDef def;
    Role         role;
};

// Lock-free assertions — build must fail if atomics are not lock-free
static_assert(std::atomic<uint32_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint32_t>");
static_assert(std::atomic<uint64_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint64_t> (session_id on 64-bit platforms)");
static_assert(std::atomic<uint8_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint8_t>");

} // namespace lpipe
