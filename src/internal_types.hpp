#pragma once

#include <cstdint>
#include <cstddef>
#include <atomic>

namespace lpipe {
namespace internal {

static constexpr uint32_t LPIPE_MAGIC            = 0x4C504950;  // "LPIP"
static constexpr uint32_t LPIPE_VERSION           = 2;  // SOA terminology (v2): Attribute/Provider/Consumer
static constexpr uint32_t LPIPE_MAX_ATTRIBUTES    = 64;
static constexpr uint64_t LPIPE_MAX_BYTES_ATTR    = 65536;       // 64 KiB max for 'bytes' type
static constexpr uint32_t LPIPE_MAX_ATTRIBUTE_NAME = 63;         // leave room for null terminator

enum class Role : uint8_t {
    Provider = 0,   // Creates/owns the shm, writes ALL attributes, can also read
    Consumer = 1,   // Opens existing shm, reads ALL attributes (cannot write)
};

struct alignas(64) ShmHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t attribute_count;
    std::atomic<uint32_t> initialized; // 0=creating, 1=ready (release-store after all descriptors written)
    uint64_t total_size;
    uint32_t provider_pid;           // PID of the Provider process
    uint8_t  _reserved[32];
    // total_size follows initialized (both 4 bytes) to keep sizeof == 64
};
static_assert(sizeof(ShmHeader) == 64, "ShmHeader must be exactly 64 bytes");

struct AttributeDesc {
    char     name[64];
    uint32_t max_records;
    uint32_t record_size;       // sizeof(RecordHeader) + sizeof(UserStruct) padded
    uint64_t buffer_offset;     // byte offset from shm base to slot 0
    uint64_t meta_offset;       // byte offset from shm base to AttributeMeta
    uint8_t  _reserved[40];
};
static_assert(sizeof(AttributeDesc) == 128, "AttributeDesc must be exactly 128 bytes");

struct RecordHeader {
    uint8_t   record_counter;
    uint8_t   _reserved[7];
    uint64_t  tx_timestamp_ns;
};
static_assert(sizeof(RecordHeader) == 16, "RecordHeader must be exactly 16 bytes");

struct alignas(64) AttributeMeta {
    std::atomic<uint32_t> write_index;    // offset 0
    std::atomic<uint32_t> read_index;     // offset 4
    std::atomic<uint64_t> session_id;     // offset 8 — per-attribute: incremented by Provider on restart
    uint8_t               _padding[48];   // offset 16 — reserved for future use
};
static_assert(sizeof(AttributeMeta) == 64, "AttributeMeta must be exactly 64 bytes");

} // namespace internal
} // namespace lpipe
