// ==========================================================================
// bench_latency.cpp — Cross-thread latency benchmark
//
// Measures one-way SPSC circular buffer latency between a writer thread
// and a reader thread communicating through MAP_SHARED|MAP_ANONYMOUS memory.
//
// The writer embeds a timestamp in each record. The reader computes the
// delta from the writer's timestamp to its own receive time. This exercises
// cross-core cache coherency, memory barriers, and true SPSC contention.
//
// Tests three record sizes:
//   - small:    8 bytes
//   - medium:  64 bytes
//   - large:  4096 bytes (4 KiB)
//
// Runs 1,000,000 iterations per record size and reports:
//   min, median (p50), p99, max latency in nanoseconds.
// ==========================================================================

#include "lpipe/internal.hpp"

#include <sys/mman.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

// -----------------------------------------------------------------
// Configuration
// -----------------------------------------------------------------
static constexpr uint32_t kMaxRecords   = 1024;
static constexpr int      kNumIters     = 1'000'000;
static constexpr int      kWarmupIters  = 10'000;

// Record types for different sizes.
// Each embeds a writer timestamp field (uint64_t) as the first member.
struct alignas(8) SmallRecord  { uint64_t writer_ts; uint64_t value; };
struct alignas(8) MediumRecord { uint64_t writer_ts; uint64_t data[7]; };   // 64 bytes
struct alignas(8) LargeRecord  { uint64_t writer_ts; uint64_t data[511]; }; // 4096 bytes

static_assert(sizeof(SmallRecord)  == 16, "small record must be 16 bytes (8 ts + 8 data)");
static_assert(sizeof(MediumRecord) == 64, "medium record must be 64 bytes");
static_assert(sizeof(LargeRecord)  == 4096, "large record must be 4096 bytes");

static constexpr uint32_t kSmallRecordSize  =
    static_cast<uint32_t>(sizeof(lpipe::internal::RecordHeader) + sizeof(SmallRecord));
static constexpr uint32_t kMediumRecordSize =
    static_cast<uint32_t>(sizeof(lpipe::internal::RecordHeader) + sizeof(MediumRecord));
static constexpr uint32_t kLargeRecordSize  =
    static_cast<uint32_t>(sizeof(lpipe::internal::RecordHeader) + sizeof(LargeRecord));

// -----------------------------------------------------------------
// Shared memory setup (MAP_SHARED | MAP_ANONYMOUS, no shm_open needed)
// -----------------------------------------------------------------
struct BenchShm {
    void*        base   = nullptr;
    size_t       size   = 0;
    lpipe::internal::AttributeMeta* meta = nullptr;

    bool init(size_t total_size, uint32_t record_size, uint32_t max_records) {
        size = total_size;
        base = mmap(nullptr, size, PROT_READ | PROT_WRITE,
                    MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) {
            perror("mmap failed");
            return false;
        }

        // Zero-initialize
        std::memset(base, 0, size);

        // Place meta at the end of the buffer region
        size_t data_size = static_cast<size_t>(record_size) * max_records;
        // Align meta to cache-line boundary
        size_t meta_offset = (data_size + 63) & ~static_cast<size_t>(63);
        if (meta_offset + sizeof(lpipe::internal::AttributeMeta) > size) {
            fprintf(stderr, "meta_offset out of bounds\n");
            return false;
        }
        meta = reinterpret_cast<lpipe::internal::AttributeMeta*>(
            static_cast<uint8_t*>(base) + meta_offset);
        // Placement-new to initialize atomics
        new (meta) lpipe::internal::AttributeMeta{};
        return true;
    }

    void destroy() {
        if (base && base != MAP_FAILED) {
            munmap(base, size);
        }
        base = nullptr;
        meta = nullptr;
    }
};

// -----------------------------------------------------------------
// Benchmark runner — one writer thread, one reader thread
// -----------------------------------------------------------------
template<typename T>
static void bench_latency(const char* label, uint32_t record_size) {
    // Allocate shared memory
    size_t data_size = static_cast<size_t>(record_size) * kMaxRecords;
    size_t meta_offset = (data_size + 63) & ~static_cast<size_t>(63);
    size_t total_size = meta_offset + sizeof(lpipe::internal::AttributeMeta);

    BenchShm shm;
    if (!shm.init(total_size, record_size, kMaxRecords)) {
        fprintf(stderr, "  %s: SKIPPED (mmap failed)\n", label);
        return;
    }

    lpipe::internal::TypedCircularBuffer<T> buf(shm.base, shm.meta,
                                       kMaxRecords, record_size);

    // Latency storage
    std::vector<double> latencies_ns;
    latencies_ns.reserve(kNumIters);

    // Shared start flag (both threads spin until this is set)
    std::atomic<bool> start_flag{false};

    // Shared done flag (writer sets this when finished)
    std::atomic<bool> writer_done{false};

    // Writer thread
    std::thread writer([&]() {
        uint8_t next_counter = 0;
        T record{};
        std::memset(&record, 0, sizeof(record));

        // Wait for start signal
        while (!start_flag.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        const int total = kWarmupIters + kNumIters;
        for (int i = 0; i < total; i++) {
            // Write the current timestamp into the record
            auto tp = std::chrono::steady_clock::now();
            record.writer_ts = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    tp.time_since_epoch()).count());

            // Push (spin-wait if buffer is full)
            lpipe::Error err;
            do {
                err = buf.try_push(record, next_counter);
                if (err == lpipe::Error::BufferFull) {
                    std::this_thread::yield();
                }
            } while (err == lpipe::Error::BufferFull);
        }

        writer_done.store(true, std::memory_order_release);
    });

    // Reader thread
    std::thread reader([&]() {
        uint8_t expected_counter = 0;
        T record{};

        // Wait for start signal
        while (!start_flag.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        const int total = kWarmupIters + kNumIters;
        for (int i = 0; i < total; i++) {
            // Pop (spin-wait if buffer is empty)
            lpipe::Error err;
            do {
                err = buf.try_pop(record, expected_counter);
                if (err == lpipe::Error::BufferEmpty) {
                    std::this_thread::yield();
                }
            } while (err == lpipe::Error::BufferEmpty);

            // Compute latency = reader_now - writer_ts
            auto reader_tp = std::chrono::steady_clock::now();
            uint64_t reader_ns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    reader_tp.time_since_epoch()).count());

            double delta_ns = static_cast<double>(reader_ns) -
                              static_cast<double>(record.writer_ts);

            // Only record after warmup
            if (i >= kWarmupIters) {
                latencies_ns.push_back(delta_ns);
            }
        }
    });

    // Start both threads simultaneously
    start_flag.store(true, std::memory_order_release);
    writer.join();
    reader.join();

    // Compute statistics
    std::sort(latencies_ns.begin(), latencies_ns.end());
    double min_ns  = latencies_ns.front();
    double max_ns  = latencies_ns.back();
    double median  = latencies_ns[kNumIters / 2];
    double p99     = latencies_ns[static_cast<size_t>(
                        static_cast<uint64_t>(kNumIters) * 99ULL / 100ULL)];

    printf("  %-12s  | %8.1f | %8.1f | %8.1f | %8.1f\n",
           label, min_ns, median, p99, max_ns);

    shm.destroy();
}

// -----------------------------------------------------------------
// Main
// -----------------------------------------------------------------
int main() {
    printf("=== bench_latency (threaded) ===\n");
    printf("Iterations: %d  (warmup: %d)\n\n", kNumIters, kWarmupIters);
    printf("  Record Size  |   Min ns | Median ns |  P99 ns |  Max ns\n");
    printf("  -------------+----------+-----------+---------+---------\n");

    bench_latency<SmallRecord>("16 B", kSmallRecordSize);
    bench_latency<MediumRecord>("64 B", kMediumRecordSize);
    bench_latency<LargeRecord>("4 KiB", kLargeRecordSize);

    printf("\nDone.\n");
    return 0;
}
