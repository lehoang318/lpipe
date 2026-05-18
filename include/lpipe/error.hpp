#pragma once

#include <cstdint>

namespace lpipe {

enum class Error : int32_t {
    Ok              =  0,
    BufferFull      = -1,     // Retained for API compatibility; never returned in losing mode
    BufferEmpty     = -2,
    // -3 gap (was NotReady, removed)
    CounterMismatch = -4,
    ShmCreateFailed = -10,
    ShmOpenFailed   = -11,
    ShmTruncFailed  = -12,
    ShmMapFailed    = -13,
    ShmLockFailed   = -14,   // fcntl lock failure (another Provider exists for this shm)
    InvalidArg      = -20,
    InvalidLayout   = -21,
    LayoutMismatch  = -22,   // AttributeDesc mismatch between endpoints
    AccessDenied    = -30,   // Consumer attempted to write
};

inline const char* error_string(Error e) {
    switch (e) {
        case Error::Ok:              return "Ok";
        case Error::BufferFull:      return "Buffer full";
        case Error::BufferEmpty:     return "Buffer empty";
        case Error::CounterMismatch: return "Counter mismatch";
        case Error::ShmCreateFailed: return "SHM create failed";
        case Error::ShmOpenFailed:   return "SHM open failed";
        case Error::ShmTruncFailed:  return "SHM truncate failed";
        case Error::ShmMapFailed:    return "SHM map failed";
        case Error::ShmLockFailed:   return "SHM lock failed";
        case Error::InvalidArg:      return "Invalid argument";
        case Error::InvalidLayout:   return "Invalid layout";
        case Error::LayoutMismatch:  return "Layout mismatch";
        case Error::AccessDenied:    return "Access denied (Consumer cannot write)";
    }
    return "Unknown error";
}

} // namespace lpipe
