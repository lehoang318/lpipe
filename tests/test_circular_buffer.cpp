#include "lpipe/internal.hpp"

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
    lpipe::internal::AttributeMeta* meta;
    uint8_t*         slots_base;
    uint32_t         max_records;
    uint32_t         record_size;

    TestBuffer(uint32_t nrecords, uint32_t rec_size)
        : max_records(nrecords)
        , record_size(rec_size)
    {
        // Allocate: AttributeMeta + nrecords * record_size, page-aligned
        size_t meta_size = sizeof(lpipe::internal::AttributeMeta);
        size_t align = 64;  // align AttributeMeta to 64 bytes
        size_t meta_offset = 0;
        // Ensure meta_offset is aligned to 64 (AttributeMeta alignment)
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

        meta = reinterpret_cast<lpipe::internal::AttributeMeta*>(raw + meta_offset);
        slots_base = raw + data_offset;
    }

    ~TestBuffer() {
        munmap(raw, raw_size);
    }

    lpipe::internal::TypedCircularBuffer<TestStruct> make_buffer() {
        return lpipe::internal::TypedCircularBuffer<TestStruct>(
            slots_base, meta, max_records, record_size);
    }
};

// -----------------------------------------------------------------
// Test 1: Push one record, pop it, verify data and counter = 1
// -----------------------------------------------------------------
static void test_push_pop_one() {
    constexpr uint32_t MAX_RECORDS = 16;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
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
// Test 2: Push beyond capacity — verify all succeed (no BufferFull)
// -----------------------------------------------------------------
static void test_provider_always_writes() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;

    // Push MAX_RECORDS * 2 — all should succeed (overwriting oldest)
    for (uint32_t i = 0; i < MAX_RECORDS * 2; i++) {
        TestStruct s{i, static_cast<double>(i), "always"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("try_push failed at " + std::to_string(i) +
                                     ": " + lpipe::error_string(err));
        }
    }
}

// -----------------------------------------------------------------
// Test 3: Pop all, then try_pop returns BufferEmpty
// -----------------------------------------------------------------
static void test_buffer_empty() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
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
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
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
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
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
    auto* hdr = reinterpret_cast<lpipe::internal::RecordHeader*>(tb.slots_base + 0 * REC_SIZE);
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
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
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
    auto* hdr = reinterpret_cast<lpipe::internal::RecordHeader*>(tb.slots_base + 0 * REC_SIZE);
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
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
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
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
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
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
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
// Test 10: session_id field in AttributeMeta
// -----------------------------------------------------------------
static void test_session_id_atomic() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    lpipe::internal::AttributeMeta* meta = tb.meta;

    // Default values should be 0
    if (meta->session_id.load() != 0) {
        throw std::runtime_error("session_id should default to 0");
    }

    // Set and verify atomic operations
    meta->session_id.store(42);
    if (meta->session_id.load() != 42) {
        throw std::runtime_error("session_id store/load failed");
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
// Test 11: provider_pid and initialized in ShmHeader
// -----------------------------------------------------------------
static void test_shm_header_fields() {
    lpipe::internal::ShmHeader hdr{};

    if (hdr.provider_pid != 0) {
        throw std::runtime_error("provider_pid should default to 0");
    }
    if (hdr.initialized != 0) {
        throw std::runtime_error("initialized should default to 0");
    }
    if (hdr.magic != 0) {
        throw std::runtime_error("magic should default to 0");
    }

    // Set fields
    hdr.magic = lpipe::internal::LPIPE_MAGIC;
    hdr.version = lpipe::internal::LPIPE_VERSION;
    hdr.attribute_count = 2;
    hdr.initialized = 1;
    hdr.total_size = 65536;
    hdr.provider_pid = static_cast<uint32_t>(getpid());

    if (hdr.magic != lpipe::internal::LPIPE_MAGIC) {
        throw std::runtime_error("magic not set correctly");
    }
    if (hdr.version != lpipe::internal::LPIPE_VERSION) {
        throw std::runtime_error("version not set correctly");
    }
    if (hdr.attribute_count != 2) {
        throw std::runtime_error("attribute_count not set correctly");
    }
    if (hdr.initialized != 1) {
        throw std::runtime_error("initialized not set correctly");
    }
    if (hdr.total_size != 65536) {
        throw std::runtime_error("total_size not set correctly");
    }
    if (hdr.provider_pid != static_cast<uint32_t>(getpid())) {
        throw std::runtime_error("provider_pid not set correctly");
    }
}

// =================================================================
// Iteration 1: Losing ring buffer tests
// =================================================================

// -----------------------------------------------------------------
// Test la: Provider always writes (push beyond capacity succeeds)
// -----------------------------------------------------------------
static void test_overwrite_detection() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;

    // Fill buffer
    for (uint32_t i = 0; i < MAX_RECORDS; i++) {
        TestStruct s{i, 0.0, "fill"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("fill push failed at " + std::to_string(i));
        }
    }

    // Push one more (overwrites oldest)
    {
        TestStruct s{99, 0.0, "over"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("overwrite push failed");
        }
    }

    // Verify write_index - read_index > max_records
    uint32_t avail = buf.available();
    if (avail <= MAX_RECORDS) {
        throw std::runtime_error("expected available > max_records, got " +
                                 std::to_string(avail));
    }
}

// -----------------------------------------------------------------
// Test lc: Consumer catch-up — verify only last max_records are readable
// -----------------------------------------------------------------
static void test_consumer_catch_up() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push MAX_RECORDS + 10 records
    constexpr uint32_t EXTRA = 10;
    for (uint32_t i = 0; i < MAX_RECORDS + EXTRA; i++) {
        TestStruct s{i, static_cast<double>(i), "catchup"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("push failed at " + std::to_string(i));
        }
    }

    // Pop all — should get exactly MAX_RECORDS records (EXTRA were overwritten)
    uint32_t popped = 0;
    while (true) {
        TestStruct received{};
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err == lpipe::Error::BufferEmpty) break;
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("pop failed at " + std::to_string(popped) +
                                     ": " + lpipe::error_string(err));
        }
        popped++;
    }
    if (popped != MAX_RECORDS) {
        throw std::runtime_error("expected " + std::to_string(MAX_RECORDS) +
                                 " records, got " + std::to_string(popped));
    }
}

// -----------------------------------------------------------------
// Test ld: Counter sync after catch-up
// -----------------------------------------------------------------
static void test_counter_sync_after_catchup() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push MAX_RECORDS + 5 records (first 5 will be overwritten)
    for (uint32_t i = 0; i < MAX_RECORDS + 5; i++) {
        TestStruct s{i, 0.0, "sync"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("push failed at " + std::to_string(i));
        }
    }

    // Pop all and verify counters match
    uint32_t popped = 0;
    while (true) {
        TestStruct received{};
        uint8_t out_c = 0;
        lpipe::Error err = buf.try_pop(received, expected_counter, nullptr, &out_c);
        if (err == lpipe::Error::BufferEmpty) break;
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("pop failed at " + std::to_string(popped) +
                                     ": " + lpipe::error_string(err));
        }
        // Verify counter matches (record #popped+5 has counter popped+6 after catch-up)
        // After catch-up: expected_counter is re-synced, then incremented before compare.
        // All pops should succeed — CounterMismatch means sync failed.
        popped++;
    }
    if (popped != MAX_RECORDS) {
        throw std::runtime_error("expected " + std::to_string(MAX_RECORDS) +
                                 " records, got " + std::to_string(popped));
    }
}

// -----------------------------------------------------------------
// Test le: Catch-up in the middle (mixed push/pop)
// -----------------------------------------------------------------
static void test_catchup_middle() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push MAX_RECORDS/2, pop MAX_RECORDS/4, push MAX_RECORDS, pop all
    for (uint32_t i = 0; i < MAX_RECORDS / 2; i++) {
        TestStruct s{i, 0.0, "mid"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("mid push failed at " + std::to_string(i));
        }
    }

    for (uint32_t i = 0; i < MAX_RECORDS / 4; i++) {
        TestStruct received{};
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("initial pop failed at " + std::to_string(i));
        }
    }

    for (uint32_t i = 0; i < MAX_RECORDS; i++) {
        TestStruct s{i + MAX_RECORDS, 0.0, "mid2"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("mid2 push failed at " + std::to_string(i));
        }
    }

    // Pop all — first pop should catch up
    uint32_t popped = 0;
    while (true) {
        TestStruct received{};
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err == lpipe::Error::BufferEmpty) break;
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("pop failed at " + std::to_string(popped) +
                                     ": " + lpipe::error_string(err));
        }
        popped++;
    }
    // Should get MAX_RECORDS records (some were consumed, some overwritten)
    if (popped != MAX_RECORDS) {
        throw std::runtime_error("expected " + std::to_string(MAX_RECORDS) +
                                 " records, got " + std::to_string(popped));
    }
}

// -----------------------------------------------------------------
// Test lf: Empty after catch-up pop
// -----------------------------------------------------------------
static void test_empty_after_catchup() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push MAX_RECORDS + 1 (one overwrite)
    for (uint32_t i = 0; i < MAX_RECORDS + 1; i++) {
        TestStruct s{i, 0.0, "empty"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("push failed at " + std::to_string(i));
        }
    }

    // Pop all records (first triggers catch-up)
    for (uint32_t i = 0; i < MAX_RECORDS; i++) {
        TestStruct received{};
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("pop failed at " + std::to_string(i) +
                                     ": " + lpipe::error_string(err));
        }
    }

    // Next pop should be empty
    TestStruct received{};
    lpipe::Error err = buf.try_pop(received, expected_counter);
    if (err != lpipe::Error::BufferEmpty) {
        throw std::runtime_error("expected BufferEmpty after catch-up drain, got " +
                                 std::string(lpipe::error_string(err)));
    }
}

// -----------------------------------------------------------------
// Test lg: Timestamp preserved on overwrite
// -----------------------------------------------------------------
static void test_timestamp_after_overwrite() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push MAX_RECORDS + 1 (one overwrite), then pop and verify timestamps
    for (uint32_t i = 0; i < MAX_RECORDS + 1; i++) {
        TestStruct s{i, 0.0, "ts"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("push failed at " + std::to_string(i));
        }
    }

    // Pop all and verify timestamps are non-zero
    uint32_t popped = 0;
    while (true) {
        TestStruct received{};
        uint64_t ts = 0;
        lpipe::Error err = buf.try_pop(received, expected_counter, &ts);
        if (err == lpipe::Error::BufferEmpty) break;
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("pop failed at " + std::to_string(popped));
        }
        if (ts == 0) {
            throw std::runtime_error("timestamp is zero at pop " +
                                     std::to_string(popped));
        }
        popped++;
    }
    if (popped != MAX_RECORDS) {
        throw std::runtime_error("expected " + std::to_string(MAX_RECORDS) +
                                 " records, got " + std::to_string(popped));
    }
}

// -----------------------------------------------------------------
// Test lh: Provider read triggers catch-up (same buffer read after overwrite)
// -----------------------------------------------------------------
static void test_read_after_overwrite() {
    constexpr uint32_t MAX_RECORDS = 8;
    constexpr uint32_t REC_SIZE = sizeof(lpipe::internal::RecordHeader) + sizeof(TestStruct);
    TestBuffer tb(MAX_RECORDS, REC_SIZE);

    auto buf = tb.make_buffer();
    uint8_t next_counter = 0;
    uint8_t expected_counter = 0;

    // Push MAX_RECORDS + 5 records (first 5 overwritten)
    for (uint32_t i = 0; i < MAX_RECORDS + 5; i++) {
        TestStruct s{i, static_cast<double>(i), "read"};
        lpipe::Error err = buf.try_push(s, next_counter);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("push failed at " + std::to_string(i));
        }
    }

    // Read all — first read triggers catch-up, returns oldest available
    // which is record #5 (the 6th push, 0-indexed). First 5 overwritten.
    uint32_t popped = 0;
    uint32_t expected_id = 5; // oldest available after 5 overwrites
    while (true) {
        TestStruct received{};
        lpipe::Error err = buf.try_pop(received, expected_counter);
        if (err == lpipe::Error::BufferEmpty) break;
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("pop failed at " + std::to_string(popped));
        }
        if (received.id != expected_id) {
            throw std::runtime_error("data mismatch at pop " + std::to_string(popped) +
                                     ": expected " + std::to_string(expected_id) +
                                     " got " + std::to_string(received.id));
        }
        expected_id++;
        popped++;
    }
    if (popped != MAX_RECORDS) {
        throw std::runtime_error("expected " + std::to_string(MAX_RECORDS) +
                                 " records, got " + std::to_string(popped));
    }
}

// -----------------------------------------------------------------
// Main
// -----------------------------------------------------------------
int main() {
    fprintf(stderr, "=== test_circular_buffer ===\n");

    TEST("Push one / pop one")                   { test_push_pop_one(); } ENDTEST();
    TEST("Provider always writes beyond capacity") { test_provider_always_writes(); } ENDTEST();
    TEST("Buffer empty detection")               { test_buffer_empty(); } ENDTEST();
    TEST("Wrap-around push/pop")                 { test_wrap_around(); } ENDTEST();
    TEST("Counter mismatch detection")           { test_counter_mismatch(); } ENDTEST();
    TEST("Blocking pop returns mismatch")        { test_blocking_pop_mismatch(); } ENDTEST();
    TEST("Timestamp non-zero and monotonic")     { test_timestamp_monotonic(); } ENDTEST();
    TEST("Counter initialization 0→1")           { test_counter_initialization(); } ENDTEST();
    TEST("Two buffers same memory")              { test_two_buffers_same_memory(); } ENDTEST();
    TEST("session_id atomic field")              { test_session_id_atomic(); } ENDTEST();
    TEST("ShmHeader fields")                     { test_shm_header_fields(); } ENDTEST();
    // Iteration 1 tests
    TEST("Overwrite detection (avail > max)")    { test_overwrite_detection(); } ENDTEST();
    TEST("Consumer catch-up (loses old records)") { test_consumer_catch_up(); } ENDTEST();
    TEST("Counter sync after catch-up")          { test_counter_sync_after_catchup(); } ENDTEST();
    TEST("Catch-up in the middle")               { test_catchup_middle(); } ENDTEST();
    TEST("Empty after catch-up pop")             { test_empty_after_catchup(); } ENDTEST();
    TEST("Timestamp preserved on overwrite")     { test_timestamp_after_overwrite(); } ENDTEST();
    TEST("Read after overwrite (catch-up)")      { test_read_after_overwrite(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
