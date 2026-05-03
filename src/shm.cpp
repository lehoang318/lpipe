#include "lpipe/shm.hpp"
#include "lpipe/common.hpp"
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <cerrno>
#include <algorithm>

namespace lpipe {

// ---------------------------------------------------------------------------
// SharedMemory
// ---------------------------------------------------------------------------

std::optional<SharedMemory> SharedMemory::Create(const char* name, size_t size) {
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0666);
    if (fd < 0) {
        return std::nullopt;
    }
    if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
        close(fd);
        shm_unlink(name);
        return std::nullopt;
    }
    void* addr = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (addr == MAP_FAILED) {
        close(fd);
        shm_unlink(name);
        return std::nullopt;
    }
    return SharedMemory(fd, addr, size, name);
}

std::optional<SharedMemory> SharedMemory::Open(const char* name) {
    int fd = shm_open(name, O_RDWR, 0666);
    if (fd < 0) {
        return std::nullopt;
    }

    // Two-step mmap: first map one page to read GlobalHeader.total_size
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size < 0) {
        close(fd);
        return std::nullopt;
    }
    size_t map_size = static_cast<size_t>(page_size);

    void* tmp = mmap(nullptr, map_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (tmp == MAP_FAILED) {
        close(fd);
        return std::nullopt;
    }

    // Read total_size from GlobalHeader
    auto* gh = static_cast<GlobalHeader*>(tmp);
    uint64_t total_size = gh->total_size;

    munmap(tmp, map_size);

    // Sanity check: total_size must be at least sizeof(GlobalHeader) and reasonable
    if (total_size < sizeof(GlobalHeader) || total_size > 1024ULL * 1024 * 1024) {
        close(fd);
        return std::nullopt;
    }

    // Second mmap with the full size
    void* addr = mmap(nullptr, total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (addr == MAP_FAILED) {
        close(fd);
        return std::nullopt;
    }

    return SharedMemory(fd, addr, total_size, name);
}

bool SharedMemory::Unlink(const char* name) {
    return shm_unlink(name) == 0;
}

SharedMemory::SharedMemory(int fd, void* data, size_t size, const char* name)
    : fd_(fd), data_(data), size_(size), name_(name) {}

SharedMemory::~SharedMemory() {
    if (data_ && data_ != MAP_FAILED) {
        munmap(data_, size_);
    }
    if (fd_ >= 0) {
        close(fd_);
    }
}

SharedMemory::SharedMemory(SharedMemory&& other) noexcept
    : fd_(other.fd_), data_(other.data_), size_(other.size_), name_(other.name_) {
    other.fd_ = -1;
    other.data_ = nullptr;
    other.size_ = 0;
    other.name_ = nullptr;
}

SharedMemory& SharedMemory::operator=(SharedMemory&& other) noexcept {
    if (this != &other) {
        // Clean up current state
        if (data_ && data_ != MAP_FAILED) {
            munmap(data_, size_);
        }
        if (fd_ >= 0) {
            close(fd_);
        }
        fd_ = other.fd_;
        data_ = other.data_;
        size_ = other.size_;
        name_ = other.name_;
        other.fd_ = -1;
        other.data_ = nullptr;
        other.size_ = 0;
        other.name_ = nullptr;
    }
    return *this;
}

// ---------------------------------------------------------------------------
// ShmManager
// ---------------------------------------------------------------------------

void ShmManager::CalculateLayout(
    const InterfaceDef* defs, size_t num_defs,
    uint64_t& metadata_offset, uint64_t& data_offset, uint64_t& total_size,
    std::vector<uint32_t>& record_sizes,
    std::vector<uint64_t>& data_offsets) const
{
    metadata_offset = AlignUp(sizeof(GlobalHeader), kCacheLineSize);
    uint64_t data_start = AlignUp(metadata_offset + num_defs * sizeof(InterfaceMetadata), kCacheLineSize);
    data_offset = data_start;

    record_sizes.resize(num_defs);
    data_offsets.resize(num_defs);

    uint64_t current_data_offset = data_start;
    for (size_t i = 0; i < num_defs; ++i) {
        uint32_t aligned_user = AlignUp(defs[i].user_struct_size, defs[i].user_struct_align);
        aligned_user = std::max(aligned_user, 8u); // at least 8 bytes
        uint32_t rec_size = sizeof(RecordHeader) + aligned_user;
        rec_size = static_cast<uint32_t>(AlignUp(rec_size, 8));
        record_sizes[i] = rec_size;

        data_offsets[i] = current_data_offset;

        uint64_t interface_data_size = static_cast<uint64_t>(defs[i].max_records) * rec_size;
        interface_data_size = AlignUp(interface_data_size, kCacheLineSize);
        current_data_offset += interface_data_size;
    }

    total_size = current_data_offset;
}

bool ShmManager::Initialize(const char* name, const InterfaceDef* defs, size_t num_defs) {
    uint64_t metadata_offset = 0, data_offset = 0, total_size = 0;
    std::vector<uint32_t> record_sizes;
    std::vector<uint64_t> data_offsets;

    CalculateLayout(defs, num_defs, metadata_offset, data_offset, total_size,
                    record_sizes, data_offsets);

    auto shm = SharedMemory::Create(name, static_cast<size_t>(total_size));
    if (!shm) {
        return false;
    }
    shm_ = std::move(shm);
    total_size_ = static_cast<size_t>(total_size);

    uint8_t* base = static_cast<uint8_t*>(shm_->data());

    // Write GlobalHeader
    auto* gh = reinterpret_cast<GlobalHeader*>(base);
    gh->magic = kMagic;
    gh->version = kVersion;
    gh->num_interfaces = static_cast<uint32_t>(num_defs);
    gh->total_size = total_size;
    gh->metadata_offset = metadata_offset;
    gh->data_offset = data_offset;

    // Write InterfaceMetadata array
    auto* meta = reinterpret_cast<InterfaceMetadata*>(base + metadata_offset);
    for (size_t i = 0; i < num_defs; ++i) {
        std::memset(meta[i].name, 0, sizeof(meta[i].name));
        std::strncpy(meta[i].name, defs[i].name, kMaxInterfaceNameLen);
        meta[i].name[kMaxInterfaceNameLen] = '\0';
        meta[i].max_records = defs[i].max_records;
        meta[i].record_size = record_sizes[i];
        meta[i].data_offset = data_offsets[i];
        meta[i].user_struct_size = defs[i].user_struct_size;
        meta[i].user_struct_offset_in_record = sizeof(RecordHeader); // 16
    }

    // Zero-initialize all record headers in every interface data region
    // This handles reused shared memory segments that may contain stale data
    for (size_t i = 0; i < num_defs; ++i) {
        uint8_t* iface_start = base + data_offsets[i];
        uint32_t rec_size = record_sizes[i];
        for (uint32_t slot = 0; slot < defs[i].max_records; ++slot) {
            auto* rh = reinterpret_cast<RecordHeader*>(iface_start + slot * static_cast<uint64_t>(rec_size));
            rh->tx_timestamp_ns = 0;
            rh->sync = 0;
            rh->record_counter = 0;
            rh->padding[0] = 0;
            rh->padding[1] = 0;
            rh->padding[2] = 0;
        }
    }

    return true;
}

bool ShmManager::Attach(const char* name) {
    auto shm = SharedMemory::Open(name);
    if (!shm) {
        return false;
    }
    shm_ = std::move(shm);
    total_size_ = shm_->size();

    auto* gh = GetGlobalHeader();
    if (!gh || gh->magic != kMagic || gh->version != kVersion) {
        shm_.reset();
        total_size_ = 0;
        return false;
    }
    return true;
}

GlobalHeader* ShmManager::GetGlobalHeader() const {
    if (!shm_) return nullptr;
    return reinterpret_cast<GlobalHeader*>(shm_->data());
}

InterfaceMetadata* ShmManager::GetMetadataArray() const {
    auto* gh = GetGlobalHeader();
    if (!gh) return nullptr;
    return reinterpret_cast<InterfaceMetadata*>(
        static_cast<uint8_t*>(shm_->data()) + gh->metadata_offset);
}

InterfaceMetadata* ShmManager::FindInterface(const char* name) const {
    auto* gh = GetGlobalHeader();
    if (!gh) return nullptr;
    auto* meta = GetMetadataArray();
    if (!meta) return nullptr;
    for (uint32_t i = 0; i < gh->num_interfaces; ++i) {
        if (std::strcmp(meta[i].name, name) == 0) {
            return &meta[i];
        }
    }
    return nullptr;
}

} // namespace lpipe
