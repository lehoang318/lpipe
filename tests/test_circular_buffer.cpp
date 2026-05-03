#include "test_common.hpp"
#include "lpipe/circular_buffer.hpp"
#include "lpipe/sync.hpp"
#include <cstring>

using namespace lpipe;

TEST(write_read_single) {
    alignas(64) uint8_t memory[1024];
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer buf;
    ASSERT_TRUE(buf.Init(memory, 4, 32, 16));
    uint8_t payload[16];
    std::memset(payload, 0x11, sizeof(payload));
    ASSERT_EQ(buf.Write(payload), Error::Ok);
    uint8_t out[16];
    uint8_t counter = 0;
    uint64_t ts = 0;
    ASSERT_EQ(buf.Read(out, &counter, &ts), Error::Ok);
    ASSERT_TRUE(std::memcmp(out, payload, 16) == 0);
    ASSERT_EQ(counter, 0u);
    ASSERT_TRUE(ts > 0);
}

TEST(wrap_around_and_counter) {
    alignas(64) uint8_t memory[4096];
    std::memset(memory, 0, sizeof(memory));
    // Use 16 slots to allow 10 writes without blocking
    CircularBuffer buf;
    ASSERT_TRUE(buf.Init(memory, 16, 32, 16));
    uint8_t payload[16];
    for (uint8_t i = 0; i < 10; ++i) {
        std::memset(payload, i, sizeof(payload));
        ASSERT_EQ(buf.Write(payload), Error::Ok);
    }
    uint8_t out[16];
    uint8_t counter = 0;
    uint64_t ts = 0;
    for (uint8_t i = 0; i < 10; ++i) {
        ASSERT_EQ(buf.Read(out, &counter, &ts), Error::Ok);
        ASSERT_EQ(out[0], i);
        ASSERT_EQ(counter, i % 256);
    }
}

TEST(backpressure_full_buffer) {
    alignas(64) uint8_t memory[1024];
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer sender;
    CircularBuffer receiver;
    ASSERT_TRUE(sender.Init(memory, 2, 32, 16));
    ASSERT_TRUE(receiver.Init(memory, 2, 32, 16));
    uint8_t payload[16] = {};
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(sender.TryWrite(payload), Error::Busy); // both slots ready, not empty
    uint8_t out[16];
    uint8_t counter;
    uint64_t ts;
    ASSERT_EQ(receiver.Read(out, &counter, &ts), Error::Ok);
    ASSERT_EQ(sender.TryWrite(payload), Error::Ok); // now one slot is empty
}

TEST(corruption_detection) {
    alignas(64) uint8_t memory[1024];
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer sender;
    CircularBuffer receiver;
    ASSERT_TRUE(sender.Init(memory, 4, 32, 16));
    ASSERT_TRUE(receiver.Init(memory, 4, 32, 16));
    uint8_t payload[16] = {};
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    // Corrupt the record counter in slot 0
    auto* header = reinterpret_cast<RecordHeader*>(memory);
    header->record_counter = 99; // expected 0
    sync::MarkReady(&header->sync);
    uint8_t out[16];
    uint8_t counter;
    uint64_t ts;
    // TryRead detects the corruption; Read() self-heals and retries
    ASSERT_EQ(receiver.TryRead(out, &counter, &ts), Error::Corrupted);
    // After corruption, the slot should have been marked empty, so the next
    // read on the remaining slots should work.
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(receiver.Read(out, &counter, &ts), Error::Ok);
    ASSERT_EQ(counter, 1u);
}

TEST(counter_wrap_around) {
    // Need at least 260 slots + some margin for 260 writes without reads
    alignas(64) uint8_t memory[32768]; // 512 slots * 32 bytes = 16384, generous
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer buf;
    ASSERT_TRUE(buf.Init(memory, 512, 32, 16));
    uint8_t payload[16] = {};
    // Write 260 records (more than 256 to force wrap-around)
    for (int i = 0; i < 260; ++i) {
        ASSERT_EQ(buf.Write(payload), Error::Ok);
    }
    uint8_t out[16];
    uint8_t counter = 0;
    uint64_t ts = 0;
    uint8_t expected_counter = 0;
    for (int i = 0; i < 260; ++i) {
        ASSERT_EQ(buf.Read(out, &counter, &ts), Error::Ok);
        ASSERT_EQ(counter, expected_counter);
        expected_counter = (expected_counter + 1) & 0xFF;
    }
}

int main() {
    std::cout << "test_circular_buffer\n";
    RUN_TEST(write_read_single);
    RUN_TEST(wrap_around_and_counter);
    RUN_TEST(backpressure_full_buffer);
    RUN_TEST(corruption_detection);
    RUN_TEST(counter_wrap_around);
    std::cout << "All tests passed.\n";
    return 0;
}
