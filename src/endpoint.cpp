#include "endpoint.hpp"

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
namespace internal {

// ============================================================================
// Static helpers
// ============================================================================

uint64_t Endpoint::compute_total_size(const AttributeDef* defs, uint32_t count) {
    // Delegate to compute_offsets to avoid duplication of layout arithmetic.
    auto buf_offsets = std::make_unique<uint64_t[]>(count > 0 ? count : 1);
    auto meta_offsets = std::make_unique<uint64_t[]>(count > 0 ? count : 1);
    return compute_offsets(defs, count, buf_offsets.get(), meta_offsets.get());
}

uint64_t Endpoint::compute_offsets(const AttributeDef* defs, uint32_t count,
                                    uint64_t* out_buffer_offsets,
                                    uint64_t* out_meta_offsets) {
    uint64_t offset = sizeof(ShmHeader);
    offset += static_cast<uint64_t>(count) * sizeof(AttributeDesc);

    for (uint32_t i = 0; i < count; i++) {
        out_buffer_offsets[i] = offset;
        uint64_t buf_sz = static_cast<uint64_t>(defs[i].record_size)
                        * static_cast<uint64_t>(defs[i].max_records);
        offset += buf_sz;

        // Round up for AttributeMeta alignment
        offset = (offset + 63) & ~uint64_t(63);
        out_meta_offsets[i] = offset;
        offset += sizeof(AttributeMeta);
    }

    return offset; // total size
}

// ============================================================================
// Constructor
// ============================================================================

Endpoint::Endpoint(const AttributeDef* defs, uint32_t count,
                   Role role, const char* shm_name)
    : count_(count)
    , role_(role)
{
    // --- Step A: Determine shm mode ---
    bool is_provider = (role_ == Role::Provider);
    uint64_t total_size = compute_total_size(defs, count);

    // Verify total_size does not exceed 1 GiB
    constexpr uint64_t kOneGiB = 1024ULL * 1024 * 1024;
    if (total_size > kOneGiB) {
        throw std::runtime_error(
            "Total shared memory size (" + std::to_string(total_size) +
            " bytes) exceeds 1 GiB limit");
    }

    bool created_fresh = false;

    if (is_provider) {
        shm_ = ShmRegion(shm_name, total_size,
                         ShmRegion::Mode::CreateOrOpen, &created_fresh);
    } else {
        shm_ = ShmRegion(shm_name, total_size,
                         ShmRegion::Mode::OpenOnly);
    }

    // --- Config-level fcntl lock (Provider only) ---
    if (is_provider) {
#ifndef LPIPE_NO_FCNTL_LOCK
        // Acquire byte-range fcntl write-lock on ShmHeader range.
        // This prevents a second Provider process from claiming the same shm.
        // On NFS or certain filesystems, fcntl byte-range locks on shm fds
        // may not work. Define LPIPE_NO_FCNTL_LOCK at compile time to
        // disable this check (useful for single-process testing or
        // environments without fcntl lock support).
        if (!shm_.acquire_byte_range_lock(
                static_cast<off_t>(0),
                static_cast<off_t>(sizeof(ShmHeader))))
        {
            throw std::runtime_error(
                "ShmLockFailed: another process is Provider for this config");
        }
#endif // !LPIPE_NO_FCNTL_LOCK
    }

    // --- Step B: On fresh create, initialize shm ---
    if (created_fresh) {
        uint8_t* base = static_cast<uint8_t*>(shm_.data());
        ShmHeader* hdr = reinterpret_cast<ShmHeader*>(base);

        // Value-initialize: zeroes everything, atomic fields are properly constructed as 0
        ::new (hdr) ShmHeader{};
        hdr->magic = LPIPE_MAGIC;
        hdr->version = LPIPE_VERSION;
        hdr->attribute_count = count_;
        hdr->initialized.store(0, std::memory_order_relaxed);
        hdr->total_size = total_size;
        hdr->provider_pid = static_cast<uint32_t>(::getpid());

        // Compute offsets
        auto buf_offsets = std::make_unique<uint64_t[]>(count_);
        auto meta_offsets = std::make_unique<uint64_t[]>(count_);
        compute_offsets(defs, count_, buf_offsets.get(), meta_offsets.get());

        // Write AttributeDesc entries and AttributeMeta
        AttributeDesc* desc_base = reinterpret_cast<AttributeDesc*>(
            base + sizeof(ShmHeader));

        for (uint32_t i = 0; i < count_; i++) {
            // Write AttributeDesc
            AttributeDesc& desc = desc_base[i];
            std::memset(&desc, 0, sizeof(desc));
            std::strncpy(desc.name, defs[i].name, 63);
            desc.name[63] = '\0';
            desc.max_records = defs[i].max_records;
            desc.record_size = defs[i].record_size;
            desc.buffer_offset = buf_offsets[i];
            desc.meta_offset = meta_offsets[i];

            // Placement-new AttributeMeta (zero-initialized)
            void* meta_ptr = base + meta_offsets[i];
            new (meta_ptr) AttributeMeta{};

            // Initialize session_id to 1 for ALL attributes (Provider writes all of them)
            // BEFORE setting the initialized flag. This avoids a race
            // where the opener reads session_id=0 during its init.
            reinterpret_cast<AttributeMeta*>(meta_ptr)->session_id.store(
                1, std::memory_order_relaxed);

            // Zero the data slots (buffer region)
            uint64_t buf_sz = static_cast<uint64_t>(defs[i].record_size)
                            * static_cast<uint64_t>(defs[i].max_records);
            std::memset(base + buf_offsets[i], 0, buf_sz);
        }

        // Release store: ensure all writes (descriptors, metadata, data slots)
        // are globally visible before setting initialized flag
        hdr->initialized.store(1, std::memory_order_release);
    }

    // --- Step C: On resume (both owner resume and opener) ---
    if (!created_fresh) {
        uint8_t* base = static_cast<uint8_t*>(shm_.data());
        ShmHeader* hdr = reinterpret_cast<ShmHeader*>(base);

        // Spin-wait for initialized == 1 (if reader)
        if (!is_provider) {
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
            // Provider resume: initialized must already be 1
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
        if (hdr->attribute_count != count_) {
            throw std::runtime_error(
                "LayoutMismatch: attribute count mismatch: expected " +
                std::to_string(count_) + ", got " +
                std::to_string(hdr->attribute_count));
        }

        // Validate total_size matches expected size
        if (hdr->total_size != total_size) {
            throw std::runtime_error(
                "LayoutMismatch: total_size mismatch: expected " +
                std::to_string(total_size) + ", got " +
                std::to_string(hdr->total_size));
        }

        // Validate AttributeDesc entries against defs
        AttributeDesc* desc_base = reinterpret_cast<AttributeDesc*>(
            base + sizeof(ShmHeader));
        for (uint32_t i = 0; i < count_; i++) {
            AttributeDesc& desc = desc_base[i];
            if (std::strncmp(desc.name, defs[i].name, 64) != 0 ||
                desc.max_records != defs[i].max_records ||
                desc.record_size != defs[i].record_size)
            {
                throw std::runtime_error(
                    "LayoutMismatch: attribute " + std::to_string(i) +
                    " (" + defs[i].name + "): expected " +
                    "name=" + defs[i].name +
                    " max_records=" + std::to_string(defs[i].max_records) +
                    " record_size=" + std::to_string(defs[i].record_size) +
                    ", got " +
                    "name=" + desc.name +
                    " max_records=" + std::to_string(desc.max_records) +
                    " record_size=" + std::to_string(desc.record_size));
            }
        }
    }

    // --- Step D: Per-attribute initialization ---
    uint8_t* base = static_cast<uint8_t*>(shm_.data());
    AttributeDesc* desc_base = reinterpret_cast<AttributeDesc*>(
        base + sizeof(ShmHeader));

    attributes_.reserve(count_);

    for (uint32_t i = 0; i < count_; i++) {
        AttributeState state{};

        // Read AttributeDesc from shm to get offsets
        AttributeDesc& desc = desc_base[i];
        uint64_t buf_off = desc.buffer_offset;
        uint64_t meta_off = desc.meta_offset;

        // Validate offsets are within the mapped region
        uint64_t buf_sz = static_cast<uint64_t>(defs[i].record_size)
                        * static_cast<uint64_t>(defs[i].max_records);
        if (buf_off + buf_sz > shm_.size() ||
            meta_off + sizeof(AttributeMeta) > shm_.size()) {
            throw std::runtime_error(
                "LayoutMismatch: attribute " + std::to_string(i) +
                " offset out of bounds");
        }

        state.buffer_base = base + buf_off;
        state.meta = reinterpret_cast<AttributeMeta*>(base + meta_off);
        state.max_records = defs[i].max_records;
        state.record_size = defs[i].record_size;

        if (is_provider) {
            // Provider initializes BOTH write-side and read-side state for all attributes
            state.next_counter = 0;
            state.expected_counter = 0;
            state.last_seen_session_id = UINT64_MAX;

            // On resume (not fresh create), increment session_id on all attributes
            if (!created_fresh) {
                uint64_t cur_session = state.meta->session_id.load(
                    std::memory_order_acquire);
                state.meta->session_id.store(
                    cur_session + 1, std::memory_order_release);
            }
        } else {
            // Consumer: initialize only read-side state for all attributes
            state.expected_counter = 0;
            state.last_seen_session_id = UINT64_MAX;
        }

        attributes_.push_back(state);
    }

    // --- Step E: Build name-to-index map ---
    for (uint32_t i = 0; i < count_; i++) {
        if (!defs[i].name) {
            throw std::invalid_argument("attribute name is null at index " +
                                        std::to_string(i));
        }
        name_to_index_[defs[i].name] = i;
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
Role Endpoint::role() const noexcept {
    return role_;
}

uint32_t Endpoint::count() const noexcept {
    return count_;
}

const ShmHeader* Endpoint::header() const {
    return reinterpret_cast<const ShmHeader*>(shm_.data());
}

uint32_t Endpoint::index_of(const char* name) const {
    auto it = name_to_index_.find(std::string(name));
    if (it != name_to_index_.end()) {
        return it->second;
    }
    return UINT32_MAX;
}

} // namespace internal
} // namespace lpipe
