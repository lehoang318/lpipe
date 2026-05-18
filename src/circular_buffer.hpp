#pragma once

#include "lpipe/error.hpp"
#include "internal_types.hpp"

#include <cstring>
#include <atomic>
#include <thread>
#include <ctime>
#include <type_traits>

namespace lpipe {
namespace internal {

template<typename T>
class TypedCircularBuffer {
    static_assert(std::is_standard_layout_v<T>, "T must be standard layout");
    static_assert(std::is_trivially_copyable_v<T>, "T must be trivially copyable");

public:
    TypedCircularBuffer(void* buffer_base, AttributeMeta* meta,
                        uint32_t max_records, uint32_t record_size) noexcept
        : buffer_base_(static_cast<uint8_t*>(buffer_base))
        , meta_(meta)
        , max_records_(max_records)
        , record_size_(record_size)
    {}

    // Non-blocking push. Always writes, overwriting oldest record if the
    // buffer is logically full (losing / drop-oldest semantics). Never
    // returns BufferFull.
    [[nodiscard]] Error try_push(const T& data, uint8_t& next_counter) {
        uint32_t wi = meta_->write_index.load(std::memory_order_relaxed);
        // No free-space check — always write, overwriting oldest if needed.

        uint32_t slot = wi % max_records_;
        auto* hdr = reinterpret_cast<RecordHeader*>(buffer_base_ + slot * record_size_);

        // Copy user data
        std::memcpy(reinterpret_cast<uint8_t*>(hdr) + sizeof(RecordHeader), &data, sizeof(T));

        // Increment and write counter
        next_counter = (next_counter + 1) & 0xFF;
        hdr->record_counter = next_counter;

        // Timestamp
        struct timespec ts = {};
        if (clock_gettime(CLOCK_MONOTONIC_RAW, &ts) != 0) {
            hdr->tx_timestamp_ns = 0;
        } else {
            hdr->tx_timestamp_ns = static_cast<uint64_t>(ts.tv_sec) * 1'000'000'000ULL
                                 + static_cast<uint64_t>(ts.tv_nsec);
        }

        // Release fence: ensure all previous stores (data, counter, timestamp)
        // are globally visible before the write_index advance.
        std::atomic_thread_fence(std::memory_order_release);

        // Advance write index
        meta_->write_index.store(wi + 1, std::memory_order_release);

        return Error::Ok;
    }

    // Non-blocking pop. Returns BufferEmpty if no data, CounterMismatch if
    // counter mismatch (genuine corruption or concurrent overwrite).
    //
    // If the Consumer has fallen behind (write_index - read_index > max_records),
    // this method automatically skips to the oldest available record and
    // re-synchronizes the counter — all within a single call.
    [[nodiscard]] Error try_pop(T& data, uint8_t& expected_counter,
                                uint64_t* out_ts = nullptr,
                                uint8_t*  out_counter = nullptr)
    {
        // Load write_index with acquire — ensures we see written data
        uint32_t wi = meta_->write_index.load(std::memory_order_acquire);
        uint32_t ri = meta_->read_index.load(std::memory_order_relaxed);

        if (wi == ri) {
            return Error::BufferEmpty;
        }

        // Detect catch-up needed: Consumer fell behind, records were overwritten
        uint32_t available = wi - ri;
        if (available > max_records_) {
            // Skip to the oldest still-available record
            ri = wi - max_records_;
            meta_->read_index.store(ri, std::memory_order_release);
            // Pre-sync expected_counter from the catch-up slot's counter
            uint32_t catchup_slot = ri % max_records_;
            auto* catchup_hdr = reinterpret_cast<RecordHeader*>(
                buffer_base_ + catchup_slot * record_size_);
            expected_counter = (catchup_hdr->record_counter - 1) & 0xFF;
        }

        // Increment expected_counter, then compare with slot's counter
        expected_counter = (expected_counter + 1) & 0xFF;

        uint32_t slot = ri % max_records_;
        auto* hdr = reinterpret_cast<RecordHeader*>(buffer_base_ + slot * record_size_);

        if (hdr->record_counter != expected_counter) {
            return Error::CounterMismatch;
        }

        // Copy data
        std::memcpy(&data, reinterpret_cast<uint8_t*>(hdr) + sizeof(RecordHeader), sizeof(T));

        if (out_ts) {
            *out_ts = hdr->tx_timestamp_ns;
        }
        if (out_counter) {
            *out_counter = hdr->record_counter;
        }

        // Advance read index
        meta_->read_index.store(ri + 1, std::memory_order_release);

        return Error::Ok;
    }

    // Rvalue overloads (SFINAE-constrained to avoid shadowing const T&)
    template<typename U = T, typename = std::enable_if_t<!std::is_lvalue_reference_v<U>>>
    [[nodiscard]] Error try_push(T&& data, uint8_t& next_counter) {
        return try_push(static_cast<const T&>(data), next_counter);
    }

    template<typename U = T, typename = std::enable_if_t<!std::is_lvalue_reference_v<U>>>
    [[nodiscard]] Error push(T&& data, uint8_t& next_counter) {
        return push(static_cast<const T&>(data), next_counter);
    }

    // Push — never blocks (always succeeds in losing / drop-oldest mode).
    [[nodiscard]] Error push(const T& data, uint8_t& next_counter) {
        return try_push(data, next_counter);
    }

    // Blocking pop — yields on BufferEmpty, returns immediately on CounterMismatch.
    [[nodiscard]] Error pop(T& data, uint8_t& expected_counter) {
        Error err;
        while (true) {
            err = try_pop(data, expected_counter);
            if (err == Error::BufferEmpty) {
                std::this_thread::yield();
                continue;
            }
            // Return immediately on CounterMismatch or Ok
            return err;
        }
    }

    [[nodiscard]] uint32_t available() const noexcept {
        return meta_->write_index.load(std::memory_order_relaxed)
             - meta_->read_index.load(std::memory_order_relaxed);
    }

    [[nodiscard]] uint32_t free_slots() const noexcept {
        uint32_t avail = available();
        return avail >= max_records_ ? 0 : max_records_ - avail;
    }

    [[nodiscard]] bool empty() const noexcept {
        return available() == 0;
    }

    [[nodiscard]] bool full() const noexcept {
        return free_slots() == 0;
    }

private:
    uint8_t*       buffer_base_;
    AttributeMeta* meta_;
    uint32_t       max_records_;
    uint32_t       record_size_;
};

} // namespace internal
} // namespace lpipe
