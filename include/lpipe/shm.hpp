#pragma once
#include <cstdint>
#include <cstddef>
#include <optional>
#include <vector>
#include "lpipe/common.hpp"

namespace lpipe {

class SharedMemory {
public:
    static std::optional<SharedMemory> Create(const char* name, size_t size);
    static std::optional<SharedMemory> Open(const char* name);
    static bool Unlink(const char* name);
    ~SharedMemory();
    SharedMemory(SharedMemory&& other) noexcept;
    SharedMemory& operator=(SharedMemory&& other) noexcept;
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;
    void* data() const { return data_; }
    size_t size() const { return size_; }
private:
    SharedMemory(int fd, void* data, size_t size, const char* name);
    int fd_;
    void* data_;
    size_t size_;
    const char* name_;
};

class ShmManager {
public:
    bool Initialize(const char* name, const InterfaceDef* defs, size_t num_defs);
    bool Attach(const char* name);
    void* Base() const { return shm_ ? shm_->data() : nullptr; }
    GlobalHeader* GetGlobalHeader() const;
    InterfaceMetadata* GetMetadataArray() const;
    InterfaceMetadata* FindInterface(const char* name) const;
    size_t TotalSize() const { return total_size_; }
private:
    std::optional<SharedMemory> shm_;
    size_t total_size_ = 0;
    void CalculateLayout(const InterfaceDef* defs, size_t num_defs,
                         uint64_t& metadata_offset, uint64_t& data_offset,
                         uint64_t& total_size,
                         std::vector<uint32_t>& record_sizes,
                         std::vector<uint64_t>& data_offsets) const;
};

} // namespace lpipe
