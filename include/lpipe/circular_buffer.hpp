#pragma once
#include <cstdint>
#include <cstddef>
#include "lpipe/common.hpp"

namespace lpipe {

class CircularBuffer {
public:
    CircularBuffer() = default;
    CircularBuffer(const CircularBuffer&) = delete;
    CircularBuffer& operator=(const CircularBuffer&) = delete;
    CircularBuffer(CircularBuffer&&) = default;
    CircularBuffer& operator=(CircularBuffer&&) = default;
    // base_data: pointer to the first record of this interface in shm
    bool Init(void* base_data, uint32_t max_records, uint32_t record_size, uint32_t user_offset);
    Error Write(const void* user_data);
    Error Read(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp);
    Error TryWrite(const void* user_data);
    Error TryRead(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp);
    Error Skip();  // mark current slot empty and advance read_index (error recovery)
    explicit operator bool() const { return data_ != nullptr; }
    uint32_t max_records() const { return max_records_; }
    uint32_t record_size() const { return record_size_; }
private:
    uint8_t* data_ = nullptr;
    uint32_t max_records_ = 0;
    uint32_t record_size_ = 0;
    uint32_t user_offset_ = 0;
    uint32_t write_index_ = 0;        // local to sender instance
    uint8_t  last_written_counter_ = 255; // local to sender
    uint32_t read_index_ = 0;         // local to receiver instance
    uint8_t  last_read_counter_ = 255;    // local to receiver
};

template <typename T>
class TypedCircularBuffer {
    static_assert(sizeof(T) <= 65536, "User struct too large");
public:
    TypedCircularBuffer() = default;
    TypedCircularBuffer(const TypedCircularBuffer&) = delete;
    TypedCircularBuffer& operator=(const TypedCircularBuffer&) = delete;
    TypedCircularBuffer(TypedCircularBuffer&&) = default;
    TypedCircularBuffer& operator=(TypedCircularBuffer&&) = default;

    bool Init(const InterfaceMetadata* meta, void* shm_base) {
        if (!meta || !shm_base) return false;
        uint8_t* data = reinterpret_cast<uint8_t*>(shm_base) + meta->data_offset;
        return base_.Init(data, meta->max_records, meta->record_size, meta->user_struct_offset_in_record);
    }

    explicit operator bool() const { return static_cast<bool>(base_); }

    Error Write(const T& data) {
        return base_.Write(&data);
    }

    Error Read(T& data, uint8_t* out_counter = nullptr, uint64_t* out_timestamp = nullptr) {
        uint8_t counter = 0;
        uint64_t ts = 0;
        Error e = base_.Read(&data, &counter, &ts);
        if (e == Error::Ok) {
            if (out_counter) *out_counter = counter;
            if (out_timestamp) *out_timestamp = ts;
        }
        return e;
    }

    Error TryWrite(const T& data) { return base_.TryWrite(&data); }

    Error TryRead(T& data, uint8_t* out_counter = nullptr, uint64_t* out_timestamp = nullptr) {
        uint8_t counter = 0;
        uint64_t ts = 0;
        Error e = base_.TryRead(&data, &counter, &ts);
        if (e == Error::Ok) {
            if (out_counter) *out_counter = counter;
            if (out_timestamp) *out_timestamp = ts;
        }
        return e;
    }

    uint32_t max_records() const { return base_.max_records(); }
    uint32_t record_size() const { return base_.record_size(); }

private:
    CircularBuffer base_;
};

} // namespace lpipe
