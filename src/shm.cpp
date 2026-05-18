#include "shm.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <cerrno>
#include <ctime>
#include <stdexcept>
#include <cstdio>

namespace lpipe {
namespace internal {

// ---------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------
ShmRegion::ShmRegion(const char* name, size_t size, Mode mode, bool* out_created)
{
    // Validate name length
    size_t name_len = std::strlen(name);
    if (name_len >= sizeof(name_)) {
        throw std::invalid_argument("shm name too long (max 255 chars)");
    }
    std::strncpy(name_, name, sizeof(name_) - 1);
    name_[sizeof(name_) - 1] = '\0';

    bool created = false;

    switch (mode) {
        case Mode::CreateOnly: {
            fd_ = shm_open(name, O_CREAT | O_RDWR | O_EXCL | O_CLOEXEC, 0600);
            if (fd_ < 0) {
                if (errno == EEXIST) {
                    throw std::runtime_error("shm segment already exists");
                }
                throw std::runtime_error(std::string("shm_open CreateOnly failed: ") +
                                         std::strerror(errno));
            }
            created = true;
            // CreateOnly does NOT set should_unlink_: the segment persists after this
            // ShmRegion is destroyed. Cleanup is the responsibility of the
            // process that uses CreateOrOpen (the actual shm provider).
            should_unlink_ = false;
            break;
        }

        case Mode::OpenOnly: {
            // Retry with exponential backoff on ENOENT
            int retries = 0;
            const int max_retries = 10;
            int delay_ms = 1;

            while (true) {
                fd_ = shm_open(name, O_RDWR | O_CLOEXEC, 0);
                if (fd_ >= 0) break;

                if (errno == ENOENT && retries < max_retries) {
                    struct timespec ts;
                    ts.tv_sec = delay_ms / 1000;
                    ts.tv_nsec = (delay_ms % 1000) * 1'000'000LL;
                    // Retry nanosleep on EINTR
                    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
                        continue;
                    }
                    delay_ms = delay_ms * 2;
                    if (delay_ms > 512) delay_ms = 512;
                    retries++;
                    continue;
                }

                throw std::runtime_error(std::string("shm_open OpenOnly failed: ") +
                                         std::strerror(errno));
            }

            // fstat size check — prevent SIGBUS
            struct stat st;
            if (fstat(fd_, &st) < 0) {
                close(fd_);
                fd_ = -1;
                throw std::runtime_error(std::string("fstat failed: ") +
                                         std::strerror(errno));
            }
            if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) < size) {
                close(fd_);
                fd_ = -1;
                throw std::runtime_error("shm size mismatch: expected >= " +
                                         std::to_string(size) + ", got " +
                                         std::to_string(st.st_size));
            }
            created = false;
            should_unlink_ = false;
            break;
        }

        case Mode::CreateOrOpen: {
            // Try CreateOnly first
            fd_ = shm_open(name, O_CREAT | O_RDWR | O_EXCL | O_CLOEXEC, 0600);
            if (fd_ >= 0) {
                created = true;
                should_unlink_ = true;
            } else if (errno == EEXIST) {
                // Fall back to OpenOnly
                fd_ = shm_open(name, O_RDWR | O_CLOEXEC, 0);
                if (fd_ < 0) {
                    throw std::runtime_error(std::string("shm_open CreateOrOpen (fallback) failed: ") +
                                             std::strerror(errno));
                }
                // fstat size check
                struct stat st;
                if (fstat(fd_, &st) < 0) {
                    close(fd_);
                    fd_ = -1;
                    throw std::runtime_error(std::string("fstat failed: ") +
                                             std::strerror(errno));
                }
                if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) < size) {
                    close(fd_);
                    fd_ = -1;
                    throw std::runtime_error("shm size mismatch: expected >= " +
                                             std::to_string(size) + ", got " +
                                             std::to_string(st.st_size));
                }
                created = false;
                should_unlink_ = false;
            } else {
                throw std::runtime_error(std::string("shm_open CreateOrOpen failed: ") +
                                         std::strerror(errno));
            }
            break;
        }

        case Mode::Recreate: {
            fd_ = shm_open(name, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
            if (fd_ < 0) {
                throw std::runtime_error(std::string("shm_open Recreate failed: ") +
                                         std::strerror(errno));
            }
            created = true;
            should_unlink_ = true;
            break;
        }
    }

    // O_CLOEXEC fallback: if kernel doesn't support O_CLOEXEC flag in shm_open,
    // set it via fcntl. We always set it unconditionally for safety.
    int flags = fcntl(fd_, F_GETFD);
    if (flags >= 0 && !(flags & FD_CLOEXEC)) {
        if (fcntl(fd_, F_SETFD, flags | FD_CLOEXEC) < 0) {
            // Non-fatal for CLOEXEC fallback
        }
    }

    // For fresh creates (and Recreate), truncate to size
    if (created) {
        if (ftruncate(fd_, static_cast<off_t>(size)) < 0) {
            if (should_unlink_) {
                shm_unlink(name_);
            }
            close(fd_);
            fd_ = -1;
            throw std::runtime_error(std::string("ftruncate failed: ") +
                                     std::strerror(errno));
        }
    }

    // mmap
    data_ = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (data_ == MAP_FAILED) {
        if (created) {
            shm_unlink(name_);
        }
        close(fd_);
        fd_ = -1;
        throw std::runtime_error(std::string("mmap failed: ") +
                                 std::strerror(errno));
    }

    size_ = size;

    // For Recreate mode, zero-initialize the region
    if (mode == Mode::Recreate && created) {
        std::memset(data_, 0, size_);
    }

    if (out_created) {
        *out_created = created;
    }
}

// ---------------------------------------------------------------
// acquire_byte_range_lock
// ---------------------------------------------------------------
bool ShmRegion::acquire_byte_range_lock(off_t offset, off_t length) {
    struct flock lock;
    lock.l_type   = F_WRLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start  = offset;
    lock.l_len    = length;
    lock.l_pid    = 0;

    int ret = fcntl(fd_, F_SETLK, &lock);
    if (ret == 0) {
        return true;
    }
    if (errno == EAGAIN || errno == EACCES) {
        return false;
    }
    throw std::runtime_error(std::string("fcntl F_SETLK failed: ") +
                             std::strerror(errno));
}

// ---------------------------------------------------------------
// release — cleanup helper
// ---------------------------------------------------------------
void ShmRegion::release() noexcept {
    if (data_ != nullptr && data_ != MAP_FAILED) {
        munmap(data_, size_);
    }
    if (fd_ >= 0) {
        close(fd_);  // releases all fcntl locks automatically
    }
    if (should_unlink_ && name_[0] != '\0') {
        shm_unlink(name_);
    }
    data_          = nullptr;
    size_          = 0;
    fd_            = -1;
    should_unlink_ = false;
    name_[0]       = '\0';
}

// ---------------------------------------------------------------
// Move constructor
// ---------------------------------------------------------------
ShmRegion::ShmRegion(ShmRegion&& other) noexcept
    : data_(other.data_)
    , size_(other.size_)
    , fd_(other.fd_)
    , should_unlink_(other.should_unlink_)
{
    // Use memcpy + explicit null-termination to avoid GCC strncpy truncation warning.
    // The source is guaranteed to be null-terminated (it was written by a ShmRegion).
    std::memcpy(name_, other.name_, sizeof(name_));
    name_[sizeof(name_) - 1] = '\0';

    other.data_          = nullptr;
    other.size_          = 0;
    other.fd_            = -1;
    other.should_unlink_ = false;
    other.name_[0]       = '\0';
}

// ---------------------------------------------------------------
// Move assignment
// ---------------------------------------------------------------
ShmRegion& ShmRegion::operator=(ShmRegion&& other) noexcept {
    if (this != &other) {
        release();

        data_          = other.data_;
        size_          = other.size_;
        fd_            = other.fd_;
        should_unlink_ = other.should_unlink_;
        std::memcpy(name_, other.name_, sizeof(name_));
        name_[sizeof(name_) - 1] = '\0';

        other.data_          = nullptr;
        other.size_          = 0;
        other.fd_            = -1;
        other.should_unlink_ = false;
        other.name_[0]       = '\0';
    }
    return *this;
}

// ---------------------------------------------------------------
// Destructor
// ---------------------------------------------------------------
ShmRegion::~ShmRegion() {
    release();
}

} // namespace internal
} // namespace lpipe
