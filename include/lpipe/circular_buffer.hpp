#pragma once

#include "lpipe/error.hpp"
#include "lpipe/common.hpp"

#include <cstring>
#include <atomic>
#include <thread>
#include <ctime>

namespace lpipe {

template<typename T>
class TypedCircularBuffer {
    static_assert(std::is_standard_layout_v<T>, "T must be standard layout");
    static_assert(std::is_trivially_copyable_v<T>, "T must be trivially copyable");

public:
    TypedCircularBuffer(void* buffer_base, InterfaceMeta* meta,
                        uint32_t max_records, uint32_t record_size) noexcept
        : buffer_base_(static_cast<uint8_t*>(buffer_base))
        , meta_(meta)
        , max_records_(max_records)
        , record_size_(record_size)
    {}

    // Non-blocking push. Returns BufferFull if no free slot.
    [[nodiscard]] Error try_push(const T& data, uint8_t& next_counter) {
        // Load read_index to see how many slots are consumed
        uint32_t ri = meta_->read_index.load(std::memory_order_acquire);
        uint32_t wi = meta_->write_index.load(std::memory_order_relaxed);

        uint32_t free = max_records_ - (wi - ri);
        if (free == 0) {
            return Error::BufferFull;
        }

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

        // Persist next_counter BEFORE the release fence
        meta_->next_counter = next_counter;

        // Release fence: ensure all previous stores (data, counter, timestamp, next_counter)
        // are globally visible before the write_index advance.
        std::atomic_thread_fence(std::memory_order_release);

        // Advance write index
        meta_->write_index.store(wi + 1, std::memory_order_release);

        return Error::Ok;
    }

    // Non-blocking pop. Returns BufferEmpty if no data, CounterMismatch if counter mismatch.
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

        uint32_t slot = ri % max_records_;
        auto* hdr = reinterpret_cast<RecordHeader*>(buffer_base_ + slot * record_size_);

        // Increment expected_counter first (0→1 on first pop), then compare
        expected_counter = (expected_counter + 1) & 0xFF;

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

    // Blocking push — yields on BufferFull until success or unrecoverable error.
    [[nodiscard]] Error push(const T& data, uint8_t& next_counter) {
        Error err;
        while ((err = try_push(data, next_counter)) == Error::BufferFull) {
            std::this_thread::yield();
        }
        return err;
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
        return max_records_ - available();
    }

    [[nodiscard]] bool empty() const noexcept {
        return available() == 0;
    }

    [[nodiscard]] bool full() const noexcept {
        return free_slots() == 0;
    }

private:
    uint8_t*       buffer_base_;
    InterfaceMeta* meta_;
    uint32_t       max_records_;
    uint32_t       record_size_;
};

} // namespace lpipe
