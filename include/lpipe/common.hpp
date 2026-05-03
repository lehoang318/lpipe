#pragma once
#include <cstdint>
#include <cstddef>
#include <ostream>

namespace lpipe {

constexpr uint64_t kMagic = 0x4C50495045000001ULL;  // 'LPIPE' + version suffix
constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxInterfaceNameLen = 63;
constexpr uint32_t kCacheLineSize = 64;

enum class Error {
    Ok = 0,
    InvalidArg,
    Exists,
    NotFound,
    Busy,
    Overflow,
    Corrupted,
};

inline std::ostream& operator<<(std::ostream& os, Error e) {
    switch (e) {
        case Error::Ok: return os << "Ok";
        case Error::InvalidArg: return os << "InvalidArg";
        case Error::Exists: return os << "Exists";
        case Error::NotFound: return os << "NotFound";
        case Error::Busy: return os << "Busy";
        case Error::Overflow: return os << "Overflow";
        case Error::Corrupted: return os << "Corrupted";
        default: return os << static_cast<int>(e);
    }
}

// 16-byte header prepended to every user record in shared memory
struct alignas(8) RecordHeader {
    uint64_t tx_timestamp_ns;    // offset 0  (8 bytes)  CLOCK_MONOTONIC
    uint32_t sync;               // offset 8  (4 bytes)  0=empty, 1=writing, 2=ready
    uint8_t  record_counter;     // offset 12 (1 byte)   auto-incremented 0-255
    uint8_t  padding[3];         // offset 13 (3 bytes)
};
static_assert(sizeof(RecordHeader) == 16, "RecordHeader size must be 16");

// Metadata for one interface, stored in the global header region
struct InterfaceMetadata {
    char     name[kMaxInterfaceNameLen + 1];
    uint32_t max_records;
    uint32_t record_size;        // total bytes per slot = sizeof(RecordHeader) + aligned_user_size
    uint64_t data_offset;        // offset from shm base to first record
    uint32_t user_struct_size;   // size of user-defined struct
    uint32_t user_struct_offset_in_record; // = sizeof(RecordHeader) = 16
};

// Header at the very start of the shared memory segment
struct alignas(8) GlobalHeader {
    uint64_t magic;
    uint32_t version;
    uint32_t num_interfaces;
    uint64_t total_size;
    uint64_t metadata_offset;
    uint64_t data_offset;
};
static_assert(sizeof(GlobalHeader) == 40, "GlobalHeader size must be 40");

// Runtime definition used to compute layout (also used by code generator)
struct InterfaceDef {
    const char* name;
    uint32_t    max_records;
    uint32_t    user_struct_size;
    uint32_t    user_struct_align;
};

// Utility: align up
inline uint64_t AlignUp(uint64_t value, uint64_t alignment) {
    uint64_t mask = alignment - 1;
    return (value + mask) & ~mask;
}

} // namespace lpipe
