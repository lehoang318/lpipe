#include "lpipe/circular_buffer.hpp"
#include "lpipe/sync.hpp"
#include <cstring>
#include <sched.h>

namespace lpipe {

bool CircularBuffer::Init(void* base_data, uint32_t max_records, uint32_t record_size, uint32_t user_offset) {
    if (!base_data || max_records == 0 || record_size <= user_offset) {
        return false;
    }
    data_ = static_cast<uint8_t*>(base_data);
    max_records_ = max_records;
    record_size_ = record_size;
    user_offset_ = user_offset;
    write_index_ = 0;
    last_written_counter_ = 255;
    read_index_ = 0;
    last_read_counter_ = 255;
    return true;
}

Error CircularBuffer::TryWrite(const void* user_data) {
    uint8_t* slot = data_ + static_cast<uint64_t>(write_index_) * record_size_;
    auto* header = reinterpret_cast<RecordHeader*>(slot);

    // Wait until empty and lock (single spin, no blocking)
    if (!sync::WaitUntilEmptyAndLock(&header->sync, 1)) {
        return Error::Busy;
    }

    // Copy user data
    std::memcpy(slot + user_offset_, user_data, record_size_ - user_offset_);

    // Set timestamp
    header->tx_timestamp_ns = sync::NowNs();

    // Increment counter
    last_written_counter_ = (last_written_counter_ + 1) & 0xFF;
    header->record_counter = last_written_counter_;

    // Mark ready
    sync::MarkReady(&header->sync);

    // Advance write index
    write_index_ = (write_index_ + 1) % max_records_;

    return Error::Ok;
}

Error CircularBuffer::Write(const void* user_data) {
    uint8_t* slot = data_ + static_cast<uint64_t>(write_index_) * record_size_;
    auto* header = reinterpret_cast<RecordHeader*>(slot);

    if (!sync::WaitUntilEmptyAndLock(&header->sync, 100000)) {
        return Error::Busy;
    }

    // Copy user data
    std::memcpy(slot + user_offset_, user_data, record_size_ - user_offset_);

    // Set timestamp
    header->tx_timestamp_ns = sync::NowNs();

    // Increment counter
    last_written_counter_ = (last_written_counter_ + 1) & 0xFF;
    header->record_counter = last_written_counter_;

    // Mark ready
    sync::MarkReady(&header->sync);

    // Advance write index
    write_index_ = (write_index_ + 1) % max_records_;

    return Error::Ok;
}

Error CircularBuffer::TryRead(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp) {
    uint8_t* slot = data_ + static_cast<uint64_t>(read_index_) * record_size_;
    auto* header = reinterpret_cast<RecordHeader*>(slot);

    if (!sync::IsReady(&header->sync)) {
        return Error::Busy;
    }

    // Read counter and check for corruption
    uint8_t counter = header->record_counter;
    uint8_t expected = (last_read_counter_ + 1) & 0xFF;

    if (counter != expected) {
        // Corruption detected: mark slot empty, advance read_index, and
        // update last_read_counter_ to the expected value so the next
        // read's expected counter matches the sender's next counter.
        sync::MarkEmpty(&header->sync);
        read_index_ = (read_index_ + 1) % max_records_;
        last_read_counter_ = expected;
        return Error::Corrupted;
    }

    // Copy user data
    if (user_data) {
        std::memcpy(user_data, slot + user_offset_, record_size_ - user_offset_);
    }

    if (out_counter) *out_counter = counter;
    if (out_timestamp) *out_timestamp = header->tx_timestamp_ns;

    last_read_counter_ = counter;

    // Mark slot empty
    sync::MarkEmpty(&header->sync);

    // Advance read index
    read_index_ = (read_index_ + 1) % max_records_;

    return Error::Ok;
}

Error CircularBuffer::Read(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp) {
    for (uint32_t attempt = 0; attempt < 100000; ++attempt) {
        Error err = TryRead(user_data, out_counter, out_timestamp);
        if (err == Error::Ok) return Error::Ok;
        if (attempt % 1000 == 0 && attempt > 0) {
            sched_yield();
        }
    }
    return Error::Busy;
}

Error CircularBuffer::Skip() {
    uint8_t* slot = data_ + static_cast<uint64_t>(read_index_) * record_size_;
    auto* header = reinterpret_cast<RecordHeader*>(slot);

    sync::MarkEmpty(&header->sync);
    last_read_counter_ = (last_read_counter_ + 1) & 0xFF;
    read_index_ = (read_index_ + 1) % max_records_;

    return Error::Ok;
}

} // namespace lpipe
