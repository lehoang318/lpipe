// ==========================================================================
// bench_throughput.cpp — Two-process throughput benchmark
//
// Uses fork() and the Endpoint API with the Owner/Reader model.
// Two processes communicate bidirectionally using TWO shm segments:
//   Process A: Owner of shm_a, Reader of shm_b
//   Process B: Reader of shm_a, Owner of shm_b
//
// Both write simultaneously on their respective Owner interfaces.
// Measures records/second over a 5-second window.
//
// Tests multiple buffer sizes: 64, 256, 1024, 4096 slots.
// ==========================================================================

#include "lpipe/endpoint.hpp"
#include "lpipe/common.hpp"
#include "lpipe/error.hpp"
#include "lpipe/shm.hpp"

#include <sys/wait.h>
#include <sys/mman.h>
#include <unistd.h>
#include <signal.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

// -----------------------------------------------------------------
// Test data types
// -----------------------------------------------------------------
struct Payload {
    uint64_t seq;
    uint64_t timestamp;
};
static_assert(std::is_standard_layout_v<Payload>);
static_assert(std::is_trivially_copyable_v<Payload>);

// -----------------------------------------------------------------
// Results shared between parent and child via mmap
// -----------------------------------------------------------------
struct SharedResults {
    std::atomic<uint64_t> parent_writes{0};
    std::atomic<uint64_t> child_writes{0};
    std::atomic<uint64_t> parent_reads{0};
    std::atomic<uint64_t> child_reads{0};
    std::atomic<bool>     done{false};
};

// -----------------------------------------------------------------
// Benchmark configuration
// -----------------------------------------------------------------
struct BenchConfig {
    uint32_t max_records;
};

static const BenchConfig kConfigs[] = {
    {64},
    {256},
    {1024},
    {4096},
};
static constexpr int kNumConfigs = sizeof(kConfigs) / sizeof(kConfigs[0]);

static constexpr auto kBenchDuration = std::chrono::seconds(5);
static int g_shm_counter = 0;

// -----------------------------------------------------------------
// Helper: unique shm name per run
// -----------------------------------------------------------------
static const char* unique_name() {
    static char buf[128];
    std::snprintf(buf, sizeof(buf), "/lpipe_bench_%d_%d",
                  static_cast<int>(getpid()), g_shm_counter++);
    return buf;
}

// -----------------------------------------------------------------
// Per-config benchmark
// -----------------------------------------------------------------
static void bench_throughput(const BenchConfig& cfg, int /*config_idx*/,
                             SharedResults* shared) {
    const char* shm_name_a = unique_name();
    const char* shm_name_b = unique_name();
    uint32_t mr = cfg.max_records;

    lpipe::InterfaceDef def = {
        "data",
        mr,
        static_cast<uint32_t>(sizeof(lpipe::RecordHeader) + sizeof(Payload)),
        static_cast<uint32_t>(alignof(Payload))
    };
    // Only 1 interface per config (simplification for the benchmark)
    constexpr uint32_t kNumIfaces = 1;

    // Fork
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return;
    }

    if (pid == 0) {
        // ---- CHILD: Reader of shm_a, Owner of shm_b ----
        lpipe::Endpoint ep_reader(&def, kNumIfaces, lpipe::Role::Reader, shm_name_a);
        lpipe::Endpoint ep_owner(&def, kNumIfaces, lpipe::Role::Owner, shm_name_b);
        Payload p{};
        std::memset(&p, 0, sizeof(p));

        // Write as fast as possible on shm_b (Owner), read as fast as possible on shm_a (Reader)
        uint64_t seq = 0;
        while (!shared->done.load(std::memory_order_relaxed)) {
            // Write on shm_b
            p.seq = seq++;
            lpipe::Error err = ep_owner.write(0, p);
            if (err == lpipe::Error::Ok) {
                shared->child_writes.fetch_add(1, std::memory_order_relaxed);
            }

            // Read on shm_a
            Payload r{};
            err = ep_reader.read(0, r);
            if (err == lpipe::Error::Ok) {
                shared->child_reads.fetch_add(1, std::memory_order_relaxed);
            }
        }

        _exit(0);
    }

    // ---- PARENT: Owner of shm_a, Reader of shm_b ----
    lpipe::Endpoint ep_owner(&def, kNumIfaces, lpipe::Role::Owner, shm_name_a);
    lpipe::Endpoint ep_reader(&def, kNumIfaces, lpipe::Role::Reader, shm_name_b);

    {
        Payload p{};
        std::memset(&p, 0, sizeof(p));

        // Reset counters
        shared->parent_writes.store(0, std::memory_order_relaxed);
        shared->child_writes.store(0, std::memory_order_relaxed);
        shared->parent_reads.store(0, std::memory_order_relaxed);
        shared->child_reads.store(0, std::memory_order_relaxed);
        shared->done.store(false, std::memory_order_relaxed);

        // Write as fast as possible on shm_a (Owner), read as fast as possible on shm_b (Reader)
        auto start = std::chrono::steady_clock::now();
        auto deadline = start + kBenchDuration;
        uint64_t seq = 0;

        while (std::chrono::steady_clock::now() < deadline) {
            // Write on shm_a
            p.seq = seq++;
            lpipe::Error err = ep_owner.write(0, p);
            if (err == lpipe::Error::Ok) {
                shared->parent_writes.fetch_add(1, std::memory_order_relaxed);
            }

            // Read on shm_b
            Payload r{};
            err = ep_reader.read(0, r);
            if (err == lpipe::Error::Ok) {
                shared->parent_reads.fetch_add(1, std::memory_order_relaxed);
            }
        }

        // Signal child to stop
        shared->done.store(true, std::memory_order_release);
    }

    // Wait for child
    int status = 0;
    {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (true) {
            pid_t ret = waitpid(pid, &status, WNOHANG);
            if (ret == pid) break;
            if (ret < 0) break;
            if (std::chrono::steady_clock::now() >= deadline) {
                kill(pid, SIGKILL);
                waitpid(pid, &status, 0);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    // Read results
    uint64_t pw = shared->parent_writes.load(std::memory_order_relaxed);
    uint64_t cw = shared->child_writes.load(std::memory_order_relaxed);
    uint64_t pr = shared->parent_reads.load(std::memory_order_relaxed);
    uint64_t cr = shared->child_reads.load(std::memory_order_relaxed);
    double   sec = kBenchDuration.count();

    printf("  %5u     | %9lu | %9lu | %9lu | %9lu | %7.0f | %7.0f\n",
           mr,
           (unsigned long)pw, (unsigned long)pr,
           (unsigned long)cw, (unsigned long)cr,
           (double)pw / sec, (double)cw / sec);
}

// -----------------------------------------------------------------
// Main
// -----------------------------------------------------------------
int main() {
    printf("=== bench_throughput ===\n");
    printf("Duration: %ld seconds per config\n\n", static_cast<long>(kBenchDuration.count()));
    printf("  Slots   |  Parent    |  Parent    |  Child     |  Child     |  Parent    |  Child    \n");
    printf("          |  Writes    |  Reads     |  Writes    |  Reads     |  (rec/s)   |  (rec/s)  \n");
    printf("  --------+------------+------------+------------+------------+------------+-----------\n");

    // Shared results via MAP_SHARED | MAP_ANONYMOUS
    SharedResults* shared = nullptr;
    {
        void* mem = mmap(nullptr, sizeof(SharedResults),
                         PROT_READ | PROT_WRITE,
                         MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (mem == MAP_FAILED) {
            perror("mmap shared results");
            return 1;
        }
        shared = new (mem) SharedResults();
    }

    for (int i = 0; i < kNumConfigs; i++) {
        bench_throughput(kConfigs[i], i, shared);
    }

    munmap(shared, sizeof(SharedResults));

    printf("\nDone.\n");
    return 0;
}
