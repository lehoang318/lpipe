#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace lpipe {
namespace internal {

class ShmRegion {
public:
    enum class Mode {
        CreateOnly,    // O_CREAT | O_EXCL | O_RDWR — fails if exists
        OpenOnly,      // O_RDWR — fails if doesn't exist
        CreateOrOpen,  // tries CreateOnly, falls back to OpenOnly
        Recreate,      // O_CREAT | O_RDWR (no O_EXCL) + zero-init
    };

    // Default constructor: creates an empty (invalid) region.
    ShmRegion() noexcept = default;

    // Create or open a named shared memory region.
    // out_created (optional): set to true if fresh create, false if opened existing.
    ShmRegion(const char* name, size_t size, Mode mode, bool* out_created = nullptr);

    // Not copyable
    ShmRegion(const ShmRegion&) = delete;
    ShmRegion& operator=(const ShmRegion&) = delete;

    // Movable
    ShmRegion(ShmRegion&& other) noexcept;
    ShmRegion& operator=(ShmRegion&& other) noexcept;

    // Destroy: unmap, close fd, release fcntl locks; if creator, unlink
    ~ShmRegion();

    void*       data()       noexcept { return data_; }
    const void* data() const noexcept { return data_; }
    size_t      size() const noexcept { return size_; }
    int         fd()   const noexcept { return fd_; }
    bool        will_unlink() const noexcept { return should_unlink_; }

    // Acquire a byte-range write-lock on a specific portion of the shm fd.
    // Used for per-attribute provider exclusivity.
    // Returns true on success, false if lock is already held by another process.
    bool acquire_byte_range_lock(off_t offset, off_t length);

private:
    void release() noexcept;

    void*  data_          = nullptr;
    size_t size_          = 0;
    int    fd_            = -1;
    bool   should_unlink_ = false;   // true if this process should unlink on destruction
    char   name_[256];               // stored for destructor shm_unlink (NAME_MAX=255 + null)
};

} // namespace internal
} // namespace lpipe
