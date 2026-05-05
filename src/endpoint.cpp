#include "lpipe/endpoint.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <memory>
#include <cerrno>
#include <unistd.h>
#include <atomic>
#include <thread>
#include <chrono>

namespace lpipe {

// ============================================================================
// Static helpers
// ============================================================================

uint64_t Endpoint::compute_total_size(const InterfaceConfig* configs, uint32_t count) {
    // Delegate to compute_offsets to avoid duplication of layout arithmetic.
    auto buf_offsets = std::make_unique<uint64_t[]>(count > 0 ? count : 1);
    auto meta_offsets = std::make_unique<uint64_t[]>(count > 0 ? count : 1);
    return compute_offsets(configs, count, buf_offsets.get(), meta_offsets.get());
}

uint64_t Endpoint::compute_offsets(const InterfaceConfig* configs, uint32_t count,
                                    uint64_t* out_buffer_offsets,
                                    uint64_t* out_meta_offsets) {
    uint64_t offset = sizeof(ShmHeader);
    offset += static_cast<uint64_t>(count) * sizeof(InterfaceDesc);

    for (uint32_t i = 0; i < count; i++) {
        out_buffer_offsets[i] = offset;
        uint64_t buf_sz = static_cast<uint64_t>(configs[i].def.record_size)
                        * static_cast<uint64_t>(configs[i].def.max_records);
        offset += buf_sz;

        // Round up for InterfaceMeta alignment
        offset = (offset + 63) & ~uint64_t(63);
        out_meta_offsets[i] = offset;
        offset += sizeof(InterfaceMeta);
    }

    return offset; // total size
}

// ============================================================================
// Constructor
// ============================================================================

Endpoint::Endpoint(const InterfaceConfig* configs, uint32_t count,
                   const char* shm_name)
    : count_(count)
{
    // --- Step A: Determine shm mode ---
    bool is_creator = (count > 0 && configs[0].role == Role::Sender);
    uint64_t total_size = compute_total_size(configs, count);

    // Verify total_size does not exceed 1 GiB
    constexpr uint64_t kOneGiB = 1024ULL * 1024 * 1024;
    if (total_size > kOneGiB) {
        throw std::runtime_error(
            "Total shared memory size (" + std::to_string(total_size) +
            " bytes) exceeds 1 GiB limit");
    }

    bool created_fresh = false;

    if (is_creator) {
        shm_ = ShmRegion(shm_name, total_size,
                         ShmRegion::Mode::CreateOrOpen, &created_fresh);
    } else {
        shm_ = ShmRegion(shm_name, total_size,
                         ShmRegion::Mode::OpenOnly);
    }

    // --- Step B: On fresh create, initialize shm ---
    if (created_fresh) {
        uint8_t* base = static_cast<uint8_t*>(shm_.data());
        ShmHeader* hdr = reinterpret_cast<ShmHeader*>(base);

        // Value-initialize: zeroes everything, atomic fields are properly constructed as 0
        ::new (hdr) ShmHeader{};
        hdr->magic = LPIPE_MAGIC;
        hdr->version = LPIPE_VERSION;
        hdr->interface_count = count_;
        hdr->initialized.store(0, std::memory_order_relaxed);
        hdr->total_size = total_size;
        hdr->creator_pid = static_cast<uint32_t>(::getpid());

        // Compute offsets
        auto buf_offsets = std::make_unique<uint64_t[]>(count_);
        auto meta_offsets = std::make_unique<uint64_t[]>(count_);
        compute_offsets(configs, count_, buf_offsets.get(), meta_offsets.get());

        // Write InterfaceDesc entries and InterfaceMeta
        InterfaceDesc* desc_base = reinterpret_cast<InterfaceDesc*>(
            base + sizeof(ShmHeader));

        for (uint32_t i = 0; i < count_; i++) {
            // Write InterfaceDesc
            InterfaceDesc& desc = desc_base[i];
            std::memset(&desc, 0, sizeof(desc));
            std::strncpy(desc.name, configs[i].def.name, 63);
            desc.name[63] = '\0';
            desc.max_records = configs[i].def.max_records;
            desc.record_size = configs[i].def.record_size;
            desc.buffer_offset = buf_offsets[i];
            desc.meta_offset = meta_offsets[i];

            // Placement-new InterfaceMeta (zero-initialized)
            void* meta_ptr = base + meta_offsets[i];
            new (meta_ptr) InterfaceMeta{};

            // For Sender interfaces, pre-initialize session_id to 1
            // BEFORE setting the initialized flag. This avoids a race
            // where the opener reads session_id=0 during its init.
            if (configs[i].role == Role::Sender) {
                reinterpret_cast<InterfaceMeta*>(meta_ptr)->session_id.store(
                    1, std::memory_order_relaxed);
            }

            // Zero the data slots (buffer region)
            uint64_t buf_sz = static_cast<uint64_t>(configs[i].def.record_size)
                            * static_cast<uint64_t>(configs[i].def.max_records);
            std::memset(base + buf_offsets[i], 0, buf_sz);
        }

        // Release store: ensure all writes (descriptors, metadata, data slots)
        // are globally visible before setting initialized flag
        hdr->initialized.store(1, std::memory_order_release);
    }

    // --- Step C: On resume (both creator resume and opener) ---
    if (!created_fresh) {
        uint8_t* base = static_cast<uint8_t*>(shm_.data());
        ShmHeader* hdr = reinterpret_cast<ShmHeader*>(base);

        // Spin-wait for initialized == 1 (if opener)
        if (!is_creator) {
            constexpr int kTimeoutMs = 5000;
            auto deadline = std::chrono::steady_clock::now()
                          + std::chrono::milliseconds(kTimeoutMs);

            while (hdr->initialized.load(std::memory_order_acquire) != 1) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    throw std::runtime_error(
                        "shm initialization timeout: waited " +
                        std::to_string(kTimeoutMs) + "ms");
                }
                std::this_thread::yield();
            }
        } else {
            // Creator resume: initialized must already be 1
            if (hdr->initialized.load(std::memory_order_acquire) != 1) {
                throw std::runtime_error(
                    "shm header not initialized on resume");
            }
        }

        // Validate header
        if (hdr->magic != LPIPE_MAGIC) {
            throw std::runtime_error(
                "ShmHeader magic mismatch: expected " +
                std::to_string(LPIPE_MAGIC) + ", got " +
                std::to_string(hdr->magic));
        }
        if (hdr->version != LPIPE_VERSION) {
            throw std::runtime_error(
                "ShmHeader version mismatch: expected " +
                std::to_string(LPIPE_VERSION) + ", got " +
                std::to_string(hdr->version));
        }
        if (hdr->interface_count != count_) {
            throw std::runtime_error(
                "LayoutMismatch: interface count mismatch: expected " +
                std::to_string(count_) + ", got " +
                std::to_string(hdr->interface_count));
        }

        // Validate total_size matches expected size
        if (hdr->total_size != total_size) {
            throw std::runtime_error(
                "LayoutMismatch: total_size mismatch: expected " +
                std::to_string(total_size) + ", got " +
                std::to_string(hdr->total_size));
        }

        // Validate InterfaceDesc entries against configs
        InterfaceDesc* desc_base = reinterpret_cast<InterfaceDesc*>(
            base + sizeof(ShmHeader));
        for (uint32_t i = 0; i < count_; i++) {
            InterfaceDesc& desc = desc_base[i];
            if (std::strncmp(desc.name, configs[i].def.name, 64) != 0 ||
                desc.max_records != configs[i].def.max_records ||
                desc.record_size != configs[i].def.record_size)
            {
                throw std::runtime_error(
                    "LayoutMismatch: interface " + std::to_string(i) +
                    " (" + configs[i].def.name + "): expected " +
                    "name=" + configs[i].def.name +
                    " max_records=" + std::to_string(configs[i].def.max_records) +
                    " record_size=" + std::to_string(configs[i].def.record_size) +
                    ", got " +
                    "name=" + desc.name +
                    " max_records=" + std::to_string(desc.max_records) +
                    " record_size=" + std::to_string(desc.record_size));
            }
        }
    }

    // --- Step D: Per-interface sender/receiver initialization ---
    uint8_t* base = static_cast<uint8_t*>(shm_.data());
    InterfaceDesc* desc_base = reinterpret_cast<InterfaceDesc*>(
        base + sizeof(ShmHeader));

    interfaces_.reserve(count_);

    for (uint32_t i = 0; i < count_; i++) {
        InterfaceState state{};

        // Read InterfaceDesc from shm to get offsets
        InterfaceDesc& desc = desc_base[i];
        uint64_t buf_off = desc.buffer_offset;
        uint64_t meta_off = desc.meta_offset;

        // Validate offsets are within the mapped region
        uint64_t buf_sz = static_cast<uint64_t>(configs[i].def.record_size)
                        * static_cast<uint64_t>(configs[i].def.max_records);
        if (buf_off + buf_sz > shm_.size() ||
            meta_off + sizeof(InterfaceMeta) > shm_.size()) {
            throw std::runtime_error(
                "LayoutMismatch: interface " + std::to_string(i) +
                " offset out of bounds");
        }

        state.buffer_base = base + buf_off;
        state.meta = reinterpret_cast<InterfaceMeta*>(base + meta_off);
        state.max_records = configs[i].def.max_records;
        state.record_size = configs[i].def.record_size;
        state.role = configs[i].role;

        if (configs[i].role == Role::Sender) {
#ifndef LPIPE_NO_FCNTL_LOCK
            // Acquire byte-range fcntl lock on InterfaceMeta region.
            // On NFS or certain filesystems, fcntl byte-range locks on shm fds
            // may not work. Define LPIPE_NO_FCNTL_LOCK at compile time to
            // disable this check (useful for single-process testing or
            // environments without fcntl lock support).
            if (!shm_.acquire_byte_range_lock(
                    static_cast<off_t>(meta_off),
                    static_cast<off_t>(sizeof(InterfaceMeta))))
            {
                throw std::runtime_error(
                    std::string("ShmLockFailed: another process is sender for interface ") +
                    configs[i].def.name);
            }
#endif // !LPIPE_NO_FCNTL_LOCK

            // Write sender_pid
            state.meta->sender_pid.store(
                static_cast<uint32_t>(::getpid()),
                std::memory_order_release);

            // Handle session_id
            if (created_fresh) {
                // Session_id already set to 1 in Step B (fresh create).
                // Don't increment — just verify it's 1.
            } else {
                // On resume: increment to create a new session
                uint64_t cur_session = state.meta->session_id.load(
                    std::memory_order_acquire);
                state.meta->session_id.store(
                    cur_session + 1, std::memory_order_release);
            }

            // Session-local counter: always reset to 0
            state.next_counter = 0;
            state.meta->next_counter = 0;
        } else {
            // Receiver: use UINT64_MAX as sentinel; lazy-init on first read()
            state.expected_counter = 0;
            state.last_seen_session_id = UINT64_MAX;
        }

        interfaces_.push_back(state);
    }
}

// ============================================================================
// Destructor
// ============================================================================
Endpoint::~Endpoint() {
    // ShmRegion destructor handles unmap, close (releases fcntl locks),
    // and unlink if this process created the shm.
    // No additional cleanup needed.
}

// ============================================================================
// Accessors
// ============================================================================
Role Endpoint::role(uint32_t index) const {
    if (index >= count_) {
        throw std::out_of_range(
            "role: interface index " + std::to_string(index) +
            " out of bounds (count=" + std::to_string(count_) + ")");
    }
    return interfaces_[index].role;
}

uint32_t Endpoint::count() const noexcept {
    return count_;
}

const ShmHeader* Endpoint::header() const {
    return reinterpret_cast<const ShmHeader*>(shm_.data());
}

} // namespace lpipe
