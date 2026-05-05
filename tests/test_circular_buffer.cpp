#include "lpipe/circular_buffer.hpp"
#include "lpipe/common.hpp"

#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

// -----------------------------------------------------------------
// Test utilities
// -----------------------------------------------------------------
static int g_failures = 0;
static int g_tests    = 0;

#define TEST(name) do { \
    g_tests++; \
    fprintf(stderr, "  Test %d: %s ... ", g_tests, name); \
    try {

#define ENDTEST() \
        fprintf(stderr, "PASSED\n"); \
    } catch (const std::exception& e) { \
        fprintf(stderr, "FAILED: %s\n", e.what()); \
        g_failures++; \
    } catch (...) { \
        fprintf(stderr, "FAILED: unknown exception\n"); \
        g_failures++; \
    } \
} while(0)

// -----------------------------------------------------------------
// Test struct
// -----------------------------------------------------------------
struct TestStruct {
    uint64_t id;
    double   value;
    char     label[16];
};
static_assert(std::is_standard_layout_v<TestStruct>);
static_assert(std::is_trivially_copyable_v<TestStruct>);

// -----------------------------------------------------------------
// Helper: create a buffer + metadata for testing
// -----------------------------------------------------------------
struct TestBuffer {
    uint8_t*         raw;
    size_t           raw_size;
    lpipe::InterfaceMeta* meta;
    uint8_t*         slots_base;
    uint32_t         max_records;
    uint32_t         record_size;

    TestBuffer(uint32_t nrecords, uint32_t rec_size)
        : max_records(nrecords)
        , record_size(rec_size)
    {
        // Allocate: InterfaceMeta + nrecords * record_size, page-aligned
        size_t meta_size = sizeof(lpipe::InterfaceMeta);
        size_t align = 64;  // align InterfaceMeta to 64 bytes
        size_t meta_offset = 0;
        // Ensure meta_offset is aligned to 64
        if (meta_offset % align != 0) {
            meta_offset += align - (meta_offset % align);
        }
        size_t data_offset = meta_offset + meta_size;
        // Align data_offset to 16 bytes (RecordHeader alignment)
        if (data_offset % 16 != 0) {
            data_offset += 16 - (data_offset % 16);
        }

        raw_size = data_offset + nrecords * rec_size;
        // Round up to page size
        long page_size = sysconf(_SC_PAGESIZE);
        raw_size = ((raw_size + page_size - 1) / page_size) * page_size;

        raw = static_cast<uint8_t*>(mmap(nullptr, raw_size,
                                         PROT_READ | PROT_WRITE,
                                         MAP_SHARED | MAP_ANONYMOUS, -1, 0));
        if (raw == MAP_FAILED) {
            throw std::runtime_error("mmap failed");
        }
        std::memset(raw, 0, raw_size);

        meta = reinterpret_cast<lpipe::InterfaceMeta*>(raw + meta_offset);
        slots_base = raw + data_offset;
    }

    ~TestBuffer() {
        munmap(raw, raw_size);
    }

    lpipe::TypedCircularBuffer<TestStruct> make_buffer() {
        return lpipe::TypedCircularBuffer<TestStruct>(
            slots_base, meta, max_records, record_size);
    }
};

// -----------------------------------------------------------------
// Test 1: Push one record, pop it, verify data and counter = 1
// -----------------------------------------------------------------
static void test_push_pop_one() {
    constexpr uint32_t MAX_RECORDS = 16;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    TestStruct sent{42, 3.14, "hello"};
    lpipe::Error err = buf.try_push(sent, next_counter);
    if (err != lpipe::Error::Ok) {
        throw std::runtime_error("try_push failed: " +
                                 std::string(lpipe::error_string(err)));
    }

    TestStruct received{};
    uint64_t ts = 0;
    uint8_t out_counter = 0;
    err = buf.try_pop(received, expected_counter, &ts, &out_counter);
    if (err != lpipe::Error::Ok) {
        throw std::runtime_error("try_pop failed: " +
                                 std::string(lpipe::error_string(err)));
    }

    if (received.id != 42 || received.value != 3.14 ||
        std::strcmp(received.label, "hello") != 0) {
        throw std::runtime_error("data mismatch");
    }
    if (out_counter != 1) {
        throw std::runtime_error("expected counter=1, got " +
                                 std::to_string(out_counter));
    }
    if (ts == 0) {
        throw std::runtime_error("timestamp should be non-zero");
    }
}

// -----------------------------------------------------------------
// Test 2: Push max_records records, then try_push returns BufferFull
// -----------------------------------------------------------------
static void test_buffer_full() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;

    // Push MAX_RECORDS
    for (uint32_t i = 0; i < MAX_RECORDS; i++) {
        TestStruct s{i, static_cast<double>(i), "full"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("try_push failed at " + std::to_string(i) +
                                     ": " + lpipe::error_string(err));
        }
    }

    // Next try_push should be full
    TestStruct s{99, 99.0, "overflow"};
    lpipe::Error err = buf.try_push(s, next_counter);
    if (err != lpipe::Error::BufferFull) {
        throw std::runtime_error("expected BufferFull, got " +
                                 std::string(lpipe::error_string(err)));
    }
}

// -----------------------------------------------------------------
// Test 3: Pop all, then try_pop returns BufferEmpty
// -----------------------------------------------------------------
static void test_buffer_empty() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push one, pop all
    TestStruct sent{1, 1.0, "test"};
    {
        lpipe::Error err = buf.try_push(sent, next_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("push failed");
    }

    TestStruct received{};
    {
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("pop failed");
    }

    // Next pop should be empty
    lpipe::Error err = buf.try_pop(received, expected_counter);
    if (err != lpipe::Error::BufferEmpty) {
        throw std::runtime_error("expected BufferEmpty, got " +
                                 std::string(lpipe::error_string(err)));
    }
}

// -----------------------------------------------------------------
// Test 4: Push N records, pop N/2, push N/2 more — verify wrap-around
// -----------------------------------------------------------------
static void test_wrap_around() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push MAX_RECORDS
    for (uint32_t i = 0; i < MAX_RECORDS; i++) {
        TestStruct s{i, static_cast<double>(i), "wrap"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("push failed at " + std::to_string(i));
        }
    }

    // Pop MAX_RECORDS/2
    for (uint32_t i = 0; i < MAX_RECORDS / 2; i++) {
        TestStruct received{};
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("try_pop failed at " + std::to_string(i));
        }
        if (received.id != i) {
            throw std::runtime_error("data mismatch at pop " + std::to_string(i));
        }
    }

    // Push MAX_RECORDS/2 more (wraps around in circular buffer)
    for (uint32_t i = 0; i < MAX_RECORDS / 2; i++) {
        TestStruct s{i + 100, 99.0, "wrap2"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("push wrap failed at " + std::to_string(i));
        }
    }

    // Buffer should be full again
    if (!buf.full()) {
        throw std::runtime_error("expected buffer to be full after wrap push");
    }

    // Pop remaining MAX_RECORDS (all data)
    for (uint32_t i = MAX_RECORDS / 2; i < MAX_RECORDS; i++) {
        TestStruct received{};
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("try_pop failed at " + std::to_string(i));
        }
        if (received.id != i) {
            throw std::runtime_error("data mismatch at pop " + std::to_string(i) +
                                     ": expected " + std::to_string(i) +
                                     " got " + std::to_string(received.id));
        }
    }

    // Pop wrap-around second half
    for (uint32_t i = 0; i < MAX_RECORDS / 2; i++) {
        TestStruct received{};
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("try_pop wrap failed at " + std::to_string(i));
        }
        if (received.id != i + 100) {
            throw std::runtime_error("wrap data mismatch at pop " +
                                     std::to_string(i));
        }
    }
}

// -----------------------------------------------------------------
// Test 5: Counter mismatch detection
// -----------------------------------------------------------------
static void test_counter_mismatch() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push a record
    TestStruct sent{1, 1.0, "corrupt"};
    {
        lpipe::Error err = buf.try_push(sent, next_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("push failed");
    }

    // Manually corrupt the record_counter in the buffer
    auto* hdr = reinterpret_cast<lpipe::RecordHeader*>(tb.slots_base + 0 * REC_SIZE);
    hdr->record_counter = 99;  // corrupt

    // Pop should detect mismatch
    TestStruct received{};
    lpipe::Error err = buf.try_pop(received, expected_counter);
    if (err != lpipe::Error::CounterMismatch) {
        throw std::runtime_error("expected CounterMismatch, got " +
                                 std::string(lpipe::error_string(err)));
    }

    // expected_counter should have been incremented to 1 (was 0, incremented before check)
    if (expected_counter != 1) {
        throw std::runtime_error("expected_counter should be 1 after increment, got " +
                                 std::to_string(expected_counter));
    }
}

// -----------------------------------------------------------------
// Test 6: Blocking pop returns CounterMismatch on corruption
// -----------------------------------------------------------------
static void test_blocking_pop_mismatch() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push a record
    TestStruct sent{1, 1.0, "blocking"};
    {
        lpipe::Error err = buf.try_push(sent, next_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("push failed");
    }

    // Corrupt counter
    auto* hdr = reinterpret_cast<lpipe::RecordHeader*>(tb.slots_base + 0 * REC_SIZE);
    hdr->record_counter = 77;

    // Blocking pop should return CounterMismatch immediately (not spin forever)
    TestStruct received{};
    lpipe::Error err = buf.pop(received, expected_counter);
    if (err != lpipe::Error::CounterMismatch) {
        throw std::runtime_error("expected CounterMismatch from blocking pop, got " +
                                 std::string(lpipe::error_string(err)));
    }
}

// -----------------------------------------------------------------
// Test 7: Timestamps are non-zero and monotonic
// -----------------------------------------------------------------
static void test_timestamp_monotonic() {
    constexpr uint32_t MAX_RECORDS = 16;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    uint64_t prev_ts = 0;
    for (int i = 0; i < 5; i++) {
        TestStruct sent{static_cast<uint64_t>(i), 0.0, "ts"};
        {
            lpipe::Error err = buf.try_push(sent, next_counter);
            if (err != lpipe::Error::Ok) throw std::runtime_error("push failed");
        }

        uint64_t ts = 0;
        TestStruct received{};
        {
            lpipe::Error err = buf.try_pop(received, expected_counter, &ts, nullptr);
            if (err != lpipe::Error::Ok) throw std::runtime_error("pop failed");
        }

        if (ts == 0) {
            throw std::runtime_error("timestamp is zero at iter " + std::to_string(i));
        }
        if (ts < prev_ts) {
            throw std::runtime_error("timestamp decreased at iter " + std::to_string(i));
        }
        prev_ts = ts;
    }
}

// -----------------------------------------------------------------
// Test 8: expected_counter starts at 0, increments on first pop
// -----------------------------------------------------------------
static void test_counter_initialization() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    if (expected_counter != 0) {
        throw std::runtime_error("expected_counter should start at 0");
    }

    TestStruct sent{1, 1.0, "init"};
    {
        lpipe::Error err = buf.try_push(sent, next_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("push failed");
    }

    // First pop: expected_counter goes 0→1
    TestStruct received{};
    uint8_t out_counter = 0;
    {
        lpipe::Error err = buf.try_pop(received, expected_counter, nullptr, &out_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("pop failed");
    }

    // expected_counter was incremented to 1
    if (expected_counter != 1) {
        throw std::runtime_error("expected_counter should be 1 after first pop, got " +
                                 std::to_string(expected_counter));
    }

    // The popped record's counter should be 1
    if (out_counter != 1) {
        throw std::runtime_error("record counter should be 1, got " +
                                 std::to_string(out_counter));
    }
}

// -----------------------------------------------------------------
// Test 9: Two buffer objects from same memory both work
// -----------------------------------------------------------------
static void test_two_buffers_same_memory() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf1 = tb.make_buffer();
    auto buf2 = tb.make_buffer();

    // Single set of counters shared between both buffer objects.
    // This validates that counter state is external (not stored in the buffer).
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push via buf1, pop via buf2
    TestStruct sent{30, 3.0, "dual"};
    {
        lpipe::Error err = buf1.try_push(sent, next_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("push via buf1 failed");
    }

    TestStruct received{};
    {
        lpipe::Error err = buf2.try_pop(received, expected_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("pop via buf2 failed");
    }
    if (received.id != 30) {
        throw std::runtime_error("dual buffer data mismatch");
    }

    // Push via buf2, pop via buf1 (wraps around)
    TestStruct sent2{40, 4.0, "dual2"};
    {
        lpipe::Error err = buf2.try_push(sent2, next_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("push via buf2 failed");
    }

    TestStruct received2{};
    {
        lpipe::Error err = buf1.try_pop(received2, expected_counter);
        if (err != lpipe::Error::Ok) throw std::runtime_error("pop via buf1 failed");
    }
    if (received2.id != 40) {
        throw std::runtime_error("dual buffer second data mismatch");
    }
}

// -----------------------------------------------------------------
// Test 10: session_id and sender_pid fields in InterfaceMeta
// -----------------------------------------------------------------
static void test_session_sender() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    lpipe::InterfaceMeta* meta = tb.meta;

    // Default values should be 0
    if (meta->session_id.load() != 0) {
        throw std::runtime_error("session_id should default to 0");
    }
    if (meta->sender_pid.load() != 0) {
        throw std::runtime_error("sender_pid should default to 0");
    }

    // Set and verify atomic operations
    meta->session_id.store(42);
    if (meta->session_id.load() != 42) {
        throw std::runtime_error("session_id store/load failed");
    }

    meta->sender_pid.store(12345);
    if (meta->sender_pid.load() != 12345) {
        throw std::runtime_error("sender_pid store/load failed");
    }

    // Atomic read-modify-write
    uint64_t prev = meta->session_id.fetch_add(1);
    if (prev != 42) {
        throw std::runtime_error("session_id fetch_add returned wrong value");
    }
    if (meta->session_id.load() != 43) {
        throw std::runtime_error("session_id increment failed");
    }
}

// -----------------------------------------------------------------
// Test 11: creator_pid and initialized in ShmHeader
// -----------------------------------------------------------------
static void test_shm_header_fields() {
    lpipe::ShmHeader hdr{};

    if (hdr.creator_pid != 0) {
        throw std::runtime_error("creator_pid should default to 0");
    }
    if (hdr.initialized != 0) {
        throw std::runtime_error("initialized should default to 0");
    }
    if (hdr.magic != 0) {
        throw std::runtime_error("magic should default to 0");
    }

    // Set fields
    hdr.magic = lpipe::LPIPE_MAGIC;
    hdr.version = lpipe::LPIPE_VERSION;
    hdr.interface_count = 2;
    hdr.initialized = 1;
    hdr.total_size = 65536;
    hdr.creator_pid = static_cast<uint32_t>(getpid());

    if (hdr.magic != lpipe::LPIPE_MAGIC) {
        throw std::runtime_error("magic not set correctly");
    }
    if (hdr.version != lpipe::LPIPE_VERSION) {
        throw std::runtime_error("version not set correctly");
    }
    if (hdr.interface_count != 2) {
        throw std::runtime_error("interface_count not set correctly");
    }
    if (hdr.initialized != 1) {
        throw std::runtime_error("initialized not set correctly");
    }
    if (hdr.total_size != 65536) {
        throw std::runtime_error("total_size not set correctly");
    }
    if (hdr.creator_pid != static_cast<uint32_t>(getpid())) {
        throw std::runtime_error("creator_pid not set correctly");
    }
}

// -----------------------------------------------------------------
// Main
// -----------------------------------------------------------------
int main() {
    fprintf(stderr, "=== test_circular_buffer ===\n");

    TEST("Push one / pop one")               { test_push_pop_one(); } ENDTEST();
    TEST("Buffer full detection")            { test_buffer_full(); } ENDTEST();
    TEST("Buffer empty detection")           { test_buffer_empty(); } ENDTEST();
    TEST("Wrap-around push/pop")             { test_wrap_around(); } ENDTEST();
    TEST("Counter mismatch detection")       { test_counter_mismatch(); } ENDTEST();
    TEST("Blocking pop returns mismatch")    { test_blocking_pop_mismatch(); } ENDTEST();
    TEST("Timestamp non-zero and monotonic") { test_timestamp_monotonic(); } ENDTEST();
    TEST("Counter initialization 0→1")       { test_counter_initialization(); } ENDTEST();
    TEST("Two buffers same memory")          { test_two_buffers_same_memory(); } ENDTEST();
    TEST("session_id and sender_pid")        { test_session_sender(); } ENDTEST();
    TEST("ShmHeader fields")                 { test_shm_header_fields(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
