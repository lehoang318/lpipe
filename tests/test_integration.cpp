// ==========================================================================
// test_integration.cpp — Provider/Consumer model integration tests
//
// Tests the Endpoint API with the Provider/Consumer model:
//   - Provider: creates/owns shm, writes ALL attributes, can also read
//   - Consumer: opens existing shm, reads ALL attributes (cannot write)
//
// Key testing patterns:
//   1. Fork-based: parent keeps Endpoint alive, child reads/writes, _exit(0)
//   2. Dead Provider persistence: Provider child _exit()s (no destructor), shm persists
//   3. Single-process: Endpoint kept alive in a single scope
// ==========================================================================

#include "lpipe/internal.hpp"
#include "lpipe/common.hpp"

#include <sys/wait.h>
#include <sys/mman.h>
#include <unistd.h>
#include <signal.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <chrono>
#include <string>
#include <stdexcept>
#include <thread>
#include <memory>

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
// Shm name generation for isolation.
// Returns pointer to a static buffer. For single-name-per-test usage
// this is fine. For tests needing multiple names, use separate buffers.
// -----------------------------------------------------------------
static const char* unique_name(const char* prefix) {
    static int counter = 0;
    static char buf[256];
    std::snprintf(buf, sizeof(buf), "/lpipe_test_%s_%d_%d",
                  prefix, static_cast<int>(getpid()), counter++);
    return buf;
}

// Buffer-based variant for tests that need multiple unique names.
static const char* unique_name_buf(const char* prefix, char* buf, size_t bufsize) {
    static int counter = 0;
    std::snprintf(buf, bufsize, "/lpipe_test_%s_%d_%d",
                  prefix, static_cast<int>(getpid()), counter++);
    return buf;
}

// RAII helper: remove shm segment on scope exit (prevents leaks on exception)
struct ShmCleanup {
    const char* name;
    explicit ShmCleanup(const char* n) : name(n) {}
    ~ShmCleanup() { if (name && name[0] == '/') shm_unlink(name); }
    ShmCleanup(const ShmCleanup&) = delete;
    ShmCleanup& operator=(const ShmCleanup&) = delete;
};

// -----------------------------------------------------------------
// Helper: read with retry using time-based deadline
// Works with both Provider and Consumer.
// -----------------------------------------------------------------
template<typename EndpointT, typename T>
static lpipe::Error read_with_retry(EndpointT& ep, uint32_t index, T& data,
                                     int timeout_ms = 5000,
                                     uint8_t* out_counter = nullptr,
                                     uint64_t* out_ts = nullptr) {
    auto deadline = std::chrono::steady_clock::now()
                  + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        lpipe::Error err = ep.read(index, data, out_ts, out_counter);
        if (err != lpipe::Error::BufferEmpty) {
            return err;
        }
        std::this_thread::yield();
    }
    return lpipe::Error::BufferEmpty;
}

// -----------------------------------------------------------------
// Helper: write — no retry needed in losing mode (writes always succeed).
// Kept as wrapper for minimal diff in existing tests.
// -----------------------------------------------------------------
template<typename EndpointT, typename T>
static lpipe::Error write_with_retry(EndpointT& ep, uint32_t index,
                                      const T& data, int /*max_retries*/ = 0) {
    return ep.write(index, data);
}

// -----------------------------------------------------------------
// Helper: wait for child process with timeout
// -----------------------------------------------------------------
static bool wait_for_child(pid_t pid, int timeout_sec, int* out_status) {
    auto deadline = std::chrono::steady_clock::now()
                  + std::chrono::seconds(timeout_sec);
    while (true) {
        int status = 0;
        pid_t ret = waitpid(pid, &status, WNOHANG);
        if (ret == pid) {
            if (out_status) *out_status = status;
            return true;
        }
        if (ret < 0) {
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// -----------------------------------------------------------------
// Test data types
// -----------------------------------------------------------------
struct DataA {
    uint64_t value;
};
static_assert(std::is_standard_layout_v<DataA>);
static_assert(std::is_trivially_copyable_v<DataA>);

struct DataB {
    uint64_t id;
    uint64_t timestamp;
};
static_assert(std::is_standard_layout_v<DataB>);
static_assert(std::is_trivially_copyable_v<DataB>);

struct DataC {
    uint64_t seq;
    uint64_t value;
};
static_assert(std::is_standard_layout_v<DataC>);
static_assert(std::is_trivially_copyable_v<DataC>);

constexpr uint32_t kTestMaxRecords = 64;

static const lpipe::AttributeDef kDefA = {
    "data_a",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::internal::RecordHeader) + sizeof(DataA)),
    static_cast<uint32_t>(alignof(DataA))
};

static const lpipe::AttributeDef kDefB = {
    "data_b",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::internal::RecordHeader) + sizeof(DataB)),
    static_cast<uint32_t>(alignof(DataB))
};

static const lpipe::AttributeDef kDefC = {
    "data_c",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::internal::RecordHeader) + sizeof(DataC)),
    static_cast<uint32_t>(alignof(DataC))
};

// ====================================================================
// Test 1: Provider writes, Consumer reads
//
// Parent=Provider writes N records on 2 attributes while holding shm.
// Child=Consumer reads N records from both attributes.
// ====================================================================
static void test_provider_writes_consumer_reads() {
    const char* shm_name = unique_name("basic");
    ShmCleanup _cleanup(shm_name);
    constexpr int N = 50;

    const lpipe::AttributeDef defs[] = {kDefA, kDefB};
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Consumer ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::internal::Consumer ep(defs, 2, shm_name);

        for (int i = 0; i < N; i++) {
            DataA a{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 0, a, 5000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "C: read attr0 %d: %s\n", i, lpipe::error_string(err)); _exit(1); }
            if (a.value != static_cast<uint64_t>(i * 10)) { _exit(2); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { _exit(3); }
        }
        for (int i = 0; i < N; i++) {
            DataB b{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 1, b, 5000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "C: read attr1 %d: %s\n", i, lpipe::error_string(err)); _exit(4); }
            if (b.id != static_cast<uint64_t>(i) || b.timestamp != static_cast<uint64_t>(i * 100)) { _exit(5); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { _exit(6); }
        }
        _exit(0);
    }

    // ---- PARENT: Provider — keep alive until child finishes ----
    close(pipefd[0]);
    {
        lpipe::internal::Provider ep(defs, 2, shm_name);

        // Write N records on both attributes
        for (int i = 0; i < N; i++) {
            DataA a{static_cast<uint64_t>(i * 10)};
            lpipe::Error err = write_with_retry(ep, 0, a, 10000);
            if (err != lpipe::Error::Ok) throw std::runtime_error("P: write attr0 failed at " + std::to_string(i));
            DataB b{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 100)};
            err = write_with_retry(ep, 1, b, 10000);
            if (err != lpipe::Error::Ok) throw std::runtime_error("P: write attr1 failed at " + std::to_string(i));
        }

        // Signal child that data is ready
        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        // Wait for child WHILE holding the Endpoint (shm alive)
        int status = 0;
        if (!wait_for_child(pid, 10, &status)) throw std::runtime_error("child timed out");
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child failed with exit code " + std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Test 2: Consumer cannot write
//
// Create a Consumer and call write() → AccessDenied.
// ====================================================================
static void test_consumer_cannot_write() {
    const char* shm_name = unique_name("rdonly");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Consumer ----
        // Use internal::Endpoint directly to test the low-level role guard.
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::internal::Endpoint ep(defs, 1, lpipe::internal::Role::Consumer, shm_name);
        DataA d{99};
        lpipe::Error err = ep.write(0, d);
        if (err != lpipe::Error::AccessDenied) {
            fprintf(stderr, "C: expected AccessDenied, got %s\n", lpipe::error_string(err));
            _exit(1);
        }
        _exit(0);
    }

    // ---- PARENT: Provider (kept alive until child finishes) ----
    close(pipefd[0]);
    {
        lpipe::internal::Provider ep(defs, 1, shm_name);

        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        int status = 0;
        if (!wait_for_child(pid, 10, &status)) throw std::runtime_error("child timed out");
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child failed with exit code " + std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Test 3: Provider can read own data
//
// Provider writes then immediately reads back (single process, no Consumer).
// ====================================================================
static void test_provider_reads_own_data() {
    const char* shm_name = unique_name("selfread");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    constexpr int N = 10;

    lpipe::internal::Provider ep(defs, 1, shm_name);

    for (int i = 0; i < N; i++) {
        DataA a{static_cast<uint64_t>(i * 10)};
        lpipe::Error err = write_with_retry(ep, 0, a, 10000);
        if (err != lpipe::Error::Ok) throw std::runtime_error("write failed at " + std::to_string(i));
    }

    for (int i = 0; i < N; i++) {
        DataA a{}; uint8_t c = 0;
        lpipe::Error err = read_with_retry(ep, 0, a, 5000, &c);
        if (err != lpipe::Error::Ok) throw std::runtime_error("read failed at " + std::to_string(i));
        if (a.value != static_cast<uint64_t>(i * 10)) throw std::runtime_error("data mismatch at " + std::to_string(i));
        if (c != static_cast<uint8_t>((i + 1) & 0xFF)) throw std::runtime_error("counter mismatch at " + std::to_string(i));
    }
}

// ====================================================================
// Test 4: Duplicate Provider prevented
//
// Parent=Provider creates shm. Child tries to create another Provider
// on same config → throws ShmLockFailed (fcntl lock prevents it).
// ====================================================================
static void test_duplicate_provider_prevented() {
    const char* shm_name = unique_name("dupe");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: try to become Provider while parent holds the lock ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        try {
            lpipe::internal::Provider ep(defs, 1, shm_name);
            fprintf(stderr, "C: unexpectedly became Provider\n");
            _exit(1);
        } catch (const std::runtime_error& e) {
            if (std::string(e.what()).find("ShmLockFailed") != std::string::npos) {
                _exit(0); // expected
            }
            fprintf(stderr, "C: unexpected error: %s\n", e.what());
            _exit(2);
        } catch (...) {
            fprintf(stderr, "C: unexpected exception type\n");
            _exit(3);
        }
    }

    // ---- PARENT: Provider (holds the fcntl lock) ----
    close(pipefd[0]);
    {
        lpipe::internal::Provider ep(defs, 1, shm_name);

        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        int status = 0;
        if (!wait_for_child(pid, 10, &status)) throw std::runtime_error("child timed out");
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child should have succeeded (expected lock failure), got exit " +
                                     std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Test 5: Crash recovery — Provider restart
//
// Provider 1 writes 10 records, _exit(0) simulating a crash (no destructor,
// so shm persists). Consumer opens, starts draining old data. Meanwhile,
// Provider 2 (resume) writes 5 new records. Consumer drains old then new,
// verifying counter restart.
// ====================================================================
static void test_crash_recovery() {
    const char* shm_name = unique_name("crash");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA, kDefB};

    // === Phase 1: Provider 1 creates shm, writes 10 records ===
    pid_t pid_p1 = fork();
    if (pid_p1 < 0) throw std::runtime_error("fork failed");

    if (pid_p1 == 0) {
        lpipe::internal::Provider ep(defs, 2, shm_name);
        for (int i = 0; i < 10; i++) {
            DataA a{static_cast<uint64_t>(i * 10)};
            if (write_with_retry(ep, 0, a, 10000) != lpipe::Error::Ok) { _exit(1); }
        }
        for (int i = 0; i < 5; i++) {
            DataB b{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 100)};
            if (write_with_retry(ep, 1, b, 10000) != lpipe::Error::Ok) { _exit(2); }
        }
        _exit(0); // _exit → no destructor → shm persists
    }
    { int s; if (!wait_for_child(pid_p1, 10, &s)) throw std::runtime_error("P1 timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("P1 failed"); }

    // === Phase 2: Consumer opens, drains old-session data ===
    pid_t pid_recv = fork();
    if (pid_recv < 0) throw std::runtime_error("fork failed");

    if (pid_recv == 0) {
        lpipe::internal::Consumer ep(defs, 2, shm_name);

        // Read 10 old-session records from attr0 (session 1, counters 1..10)
        for (int i = 0; i < 10; i++) {
            DataA a{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 0, a, 5000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "C: old %d: %s\n", i, lpipe::error_string(err)); _exit(1); }
            if (a.value != static_cast<uint64_t>(i * 10)) { _exit(2); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { _exit(3); }
        }

        // Drain old attr1 records
        for (int i = 0; i < 5; i++) {
            DataB b{};
            lpipe::Error err = read_with_retry(ep, 1, b, 5000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "C: old attr1 %d: %s\n", i, lpipe::error_string(err)); _exit(7); }
            if (b.id != static_cast<uint64_t>(i)) { _exit(8); }
        }

        // Wait for Provider 2's new records (session 2, counters 1..5)
        for (int i = 0; i < 5; i++) {
            DataA a{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 0, a, 10000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "C: new %d: %s\n", i, lpipe::error_string(err)); _exit(4); }
            uint64_t exp = static_cast<uint64_t>(999 - i);
            if (a.value != exp) { _exit(5); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { _exit(6); }
        }

        _exit(0);
    }

    // Give Consumer a head start so it's in read_with_retry for phase 3
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // === Phase 3: Provider 2 resumes (existing shm), writes 5 records ===
    pid_t pid_p2 = fork();
    if (pid_p2 < 0) throw std::runtime_error("fork failed");

    if (pid_p2 == 0) {
        lpipe::internal::Provider ep(defs, 2, shm_name);
        for (int i = 0; i < 5; i++) {
            DataA a{static_cast<uint64_t>(999 - i)};
            if (write_with_retry(ep, 0, a, 10000) != lpipe::Error::Ok) { _exit(1); }
        }
        _exit(0);
    }
    { int s; if (!wait_for_child(pid_p2, 10, &s)) throw std::runtime_error("P2 timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("P2 failed"); }

    // Wait for Consumer
    int status_r = 0;
    if (!wait_for_child(pid_recv, 15, &status_r)) throw std::runtime_error("receiver timed out");
    if (!WIFEXITED(status_r) || WEXITSTATUS(status_r) != 0) {
        throw std::runtime_error("receiver failed: exit " + std::to_string(WEXITSTATUS(status_r)));
    }
}

// ====================================================================
// Test 6: Multi-config Consumer
//
// Two separate shm segments, each with its own Provider.
// One Consumer reads from both segments.
//
// Strategy: signal both Providers to write, wait for them to finish
// (_exit → shm persists), then create the Consumer and read.
// ====================================================================
static void test_multi_config_consumer() {
    char shm_a_buf[64], shm_b_buf[64];
    const char* shm_a = unique_name_buf("mca", shm_a_buf, sizeof(shm_a_buf));
    const char* shm_b = unique_name_buf("mcb", shm_b_buf, sizeof(shm_b_buf));
    ShmCleanup _cleanup_a(shm_a);
    ShmCleanup _cleanup_b(shm_b);

    const lpipe::AttributeDef defs_a[] = {kDefA, kDefB};
    const lpipe::AttributeDef defs_b[] = {kDefC};
    constexpr int N = 20;

    // Sync pipes: one per Provider
    int pipe_a[2], pipe_b[2];
    if (pipe(pipe_a) != 0 || pipe(pipe_b) != 0) throw std::runtime_error("pipe failed");

    // ---- Fork Provider A ----
    pid_t pid_provider_a = fork();
    if (pid_provider_a < 0) throw std::runtime_error("fork failed");

    if (pid_provider_a == 0) {
        close(pipe_a[1]); close(pipe_b[0]); close(pipe_b[1]);
        char sig;
        if (read(pipe_a[0], &sig, 1) != 1) _exit(10);
        close(pipe_a[0]);

        lpipe::internal::Provider ep(defs_a, 2, shm_a);
        for (int i = 0; i < N; i++) {
            DataA a{static_cast<uint64_t>(i * 10)};
            if (write_with_retry(ep, 0, a, 10000) != lpipe::Error::Ok) _exit(1);
            DataB b{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 100)};
            if (write_with_retry(ep, 1, b, 10000) != lpipe::Error::Ok) _exit(2);
        }
        _exit(0);
    }

    // ---- Fork Provider B ----
    pid_t pid_provider_b = fork();
    if (pid_provider_b < 0) throw std::runtime_error("fork failed");

    if (pid_provider_b == 0) {
        close(pipe_b[1]); close(pipe_a[0]); close(pipe_a[1]);
        char sig;
        if (read(pipe_b[0], &sig, 1) != 1) _exit(10);
        close(pipe_b[0]);

        lpipe::internal::Provider ep(defs_b, 1, shm_b);
        for (int i = 0; i < N; i++) {
            DataC c{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 5)};
            if (write_with_retry(ep, 0, c, 10000) != lpipe::Error::Ok) _exit(1);
        }
        _exit(0);
    }

    // ---- Parent: signal both, then read ----
    close(pipe_a[0]); close(pipe_b[0]);

    // Signal both Providers to write
    char sig = 'G';
    if (write(pipe_a[1], &sig, 1) != 1 || write(pipe_b[1], &sig, 1) != 1) {
        throw std::runtime_error("parent: pipe write failed");
    }

    // Wait for both Providers to finish (shm persists via _exit)
    {
        int s_a, s_b;
        if (!wait_for_child(pid_provider_a, 10, &s_a)) throw std::runtime_error("provider_a timed out");
        if (!wait_for_child(pid_provider_b, 10, &s_b)) throw std::runtime_error("provider_b timed out");
        if (!WIFEXITED(s_a) || WEXITSTATUS(s_a) != 0) throw std::runtime_error("provider_a failed");
        if (!WIFEXITED(s_b) || WEXITSTATUS(s_b) != 0) throw std::runtime_error("provider_b failed");
    }

    // Now open both segments as Consumer (both shms guaranteed to exist)
    {
        lpipe::internal::Consumer ep_a(defs_a, 2, shm_a);
        lpipe::internal::Consumer ep_b(defs_b, 1, shm_b);

        // Read from config_a
        for (int i = 0; i < N; i++) {
            DataA a{}; uint8_t ca = 0;
            lpipe::Error err = read_with_retry(ep_a, 0, a, 5000, &ca);
            if (err != lpipe::Error::Ok) throw std::runtime_error("multi: attr0 fail " + std::to_string(i));
            if (a.value != static_cast<uint64_t>(i * 10)) throw std::runtime_error("multi: attr0 data " + std::to_string(i));

            DataB b{}; uint8_t cb = 0;
            err = read_with_retry(ep_a, 1, b, 5000, &cb);
            if (err != lpipe::Error::Ok) throw std::runtime_error("multi: attr1 fail " + std::to_string(i));
            if (b.id != static_cast<uint64_t>(i)) throw std::runtime_error("multi: attr1 data " + std::to_string(i));
        }

        // Read from config_b
        for (int i = 0; i < N; i++) {
            DataC c{}; uint8_t cc = 0;
            lpipe::Error err = read_with_retry(ep_b, 0, c, 5000, &cc);
            if (err != lpipe::Error::Ok) throw std::runtime_error("multi: attr2 fail " + std::to_string(i));
            if (c.seq != static_cast<uint64_t>(i) || c.value != static_cast<uint64_t>(i * 5))
                throw std::runtime_error("multi: attr2 data " + std::to_string(i));
        }
    }

    close(pipe_a[1]);
    close(pipe_b[1]);
}

// ====================================================================
// Test 7: Layout mismatch
//
// Owner with 2 interfaces. Reader tries same count but different
// record_size for one interface → LayoutMismatch.
// Parent=Owner holds the shm, child attempts as Reader with bad layout.
// ====================================================================
static void test_layout_mismatch() {
    const char* shm_name = unique_name("layout");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs_owner[] = {kDefA, kDefB};

    // Bad config: same attribute count, but data_b has wrong record_size
    // Use a SMALLER record_size so the child's expected total_size
    // fits within the parent's shm (fstat passes), then the AttributeDesc
    // validation catches the mismatch.
    lpipe::AttributeDef defs_bad[2] = {kDefA, kDefB};
    defs_bad[1].record_size = kDefB.record_size - 8; // smaller than actual

    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Consumer with wrong record_size ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        try {
            lpipe::internal::Consumer ep(defs_bad, 2, shm_name);
            fprintf(stderr, "C: unexpectedly opened shm with wrong record_size\n");
            _exit(1);
        } catch (const std::runtime_error& e) {
            if (std::string(e.what()).find("LayoutMismatch") != std::string::npos) {
                _exit(0);
            }
            fprintf(stderr, "C: unexpected error: %s\n", e.what());
            _exit(2);
        } catch (...) {
            fprintf(stderr, "C: unexpected exception type\n");
            _exit(3);
        }
    }

    // ---- PARENT: Provider with 2 attributes ----
    close(pipefd[0]);
    {
        lpipe::internal::Provider ep(defs_owner, 2, shm_name);

        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        int status = 0;
        if (!wait_for_child(pid, 10, &status)) throw std::runtime_error("child timed out");
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child failed with exit code " + std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Test 8: Version mismatch
//
// Create a v1-style segment manually, then try to open with v2 Owner
// → version mismatch error.
// ====================================================================
static void test_version_mismatch() {
    const char* shm_name = unique_name("version");
    ShmCleanup _cleanup(shm_name);

    // Clean up any previous segment, then create a fresh one with CreateOnly
    // (CreateOnly does NOT set should_unlink_, so the shm persists after
    // the ShmRegion is destroyed).
    shm_unlink(shm_name);

    constexpr size_t kTotalSize = 4096;
    {
        lpipe::internal::ShmRegion shm(shm_name, kTotalSize, lpipe::internal::ShmRegion::Mode::CreateOnly);
        auto* hdr = static_cast<lpipe::internal::ShmHeader*>(shm.data());
        hdr->magic = lpipe::internal::LPIPE_MAGIC;
        hdr->version = 1;  // v1 (current is v2)
        hdr->attribute_count = 1;
        hdr->initialized.store(1, std::memory_order_release);
        hdr->total_size = kTotalSize;
        // ShmRegion destructor does NOT unlink (CreateOnly has should_unlink_=false)
    }

    const lpipe::AttributeDef defs[] = {kDefA};

    bool threw = false;
    try {
        lpipe::internal::Provider ep(defs, 1, shm_name);
    } catch (const std::runtime_error& e) {
        if (std::string(e.what()).find("version mismatch") != std::string::npos) {
            threw = true;
        } else {
            fprintf(stderr, "Unexpected error: %s\n", e.what());
        }
    }
    if (!threw) {
        throw std::runtime_error("expected version mismatch exception");
    }
}

// ====================================================================
// Test 9: Bounds checking
//
// write(999) and read(999) throw std::out_of_range.
// ====================================================================
static void test_bounds_checking() {
    const char* shm_name = unique_name("bounds");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA, kDefB};
    lpipe::internal::Provider ep(defs, 2, shm_name);

    DataA d{42};
    lpipe::Error err = ep.write(0, d);
    if (err != lpipe::Error::Ok) throw std::runtime_error("valid write failed");

    // write(999) should throw
    bool threw = false;
    try { ep.write(999, d); } catch (const std::out_of_range&) { threw = true; }
    if (!threw) throw std::runtime_error("write(999) should throw std::out_of_range");

    // read(999) should throw
    threw = false;
    DataA rd{};
    try { ep.read(999, rd); } catch (const std::out_of_range&) { threw = true; }
    if (!threw) throw std::runtime_error("read(999) should throw std::out_of_range");
}

// ====================================================================
// Test 10: Accessors
//
// role(), count(), header() checks for both Provider and Consumer.
// ====================================================================
static void test_accessors() {
    const char* shm_name = unique_name("access");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA, kDefB};

    // Test Provider accessors — keep alive while Consumer also accesses
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Consumer accessors ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::internal::Consumer ep(defs, 2, shm_name);

        if (ep.count() != 2) { fprintf(stderr, "Consumer count() should be 2\n"); _exit(2); }

        const lpipe::internal::ShmHeader* hdr = ep.header();
        if (hdr == nullptr) { fprintf(stderr, "Consumer header() null\n"); _exit(3); }
        if (hdr->magic != lpipe::internal::LPIPE_MAGIC) { _exit(4); }
        if (hdr->version != lpipe::internal::LPIPE_VERSION) { _exit(5); }
        if (hdr->attribute_count != 2) { _exit(6); }
        if (hdr->initialized.load(std::memory_order_relaxed) != 1) { _exit(7); }

        _exit(0);
    }

    // ---- PARENT: Provider accessors (kept alive while child reads) ----
    close(pipefd[0]);
    {
        lpipe::internal::Provider ep(defs, 2, shm_name);

        if (ep.count() != 2) throw std::runtime_error("Provider count() should be 2");

        const lpipe::internal::ShmHeader* hdr = ep.header();
        if (hdr == nullptr) throw std::runtime_error("header() returned null");
        if (hdr->magic != lpipe::internal::LPIPE_MAGIC) throw std::runtime_error("header magic mismatch");
        if (hdr->version != lpipe::internal::LPIPE_VERSION) throw std::runtime_error("header version mismatch");
        if (hdr->attribute_count != 2) throw std::runtime_error("header attribute_count mismatch");
        if (hdr->initialized.load(std::memory_order_relaxed) != 1) throw std::runtime_error("header initialized should be 1");
        if (hdr->provider_pid != static_cast<uint32_t>(getpid())) throw std::runtime_error("header provider_pid mismatch");

        // Signal child to check Consumer accessors
        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        int status = 0;
        if (!wait_for_child(pid, 10, &status)) throw std::runtime_error("child timed out");
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child failed with exit code " + std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Test 11: AttributeMeta session_id increments on Provider restart
//
// Provider 1 (forked, _exit) creates shm fresh → session_id=1.
// Provider 2 (parent) resumes → session_id=2.
// Provider 3 (parent) resumes → session_id=3.
// ====================================================================
static void test_session_id_increment() {
    const char* shm_name = unique_name("session");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};

    // ---- Provider 1: forks, creates shm fresh, verifies session_id=1 ----
    pid_t pid_p1 = fork();
    if (pid_p1 < 0) throw std::runtime_error("fork failed");

    if (pid_p1 == 0) {
        lpipe::internal::Provider ep(defs, 1, shm_name);
        const lpipe::internal::ShmHeader* hdr = ep.header();
        auto* desc = reinterpret_cast<const lpipe::internal::AttributeDesc*>(
            reinterpret_cast<const uint8_t*>(hdr) + sizeof(lpipe::internal::ShmHeader));
        auto* meta = reinterpret_cast<const lpipe::internal::AttributeMeta*>(
            reinterpret_cast<const uint8_t*>(hdr) + desc->meta_offset);
        if (meta->session_id.load(std::memory_order_acquire) != 1) {
            fprintf(stderr, "P1: session_id should be 1, got %lu\n",
                    (unsigned long)meta->session_id.load(std::memory_order_acquire));
            _exit(1);
        }
        _exit(0); // shm persists (no destructor)
    }
    { int s; if (!wait_for_child(pid_p1, 10, &s)) throw std::runtime_error("P1 timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("P1 failed"); }

    // ---- Provider 2: resumes (existing shm), session_id should be 2 ----
    {
        lpipe::internal::Provider ep(defs, 1, shm_name);
        const lpipe::internal::ShmHeader* hdr = ep.header();
        auto* desc = reinterpret_cast<const lpipe::internal::AttributeDesc*>(
            reinterpret_cast<const uint8_t*>(hdr) + sizeof(lpipe::internal::ShmHeader));
        auto* meta = reinterpret_cast<const lpipe::internal::AttributeMeta*>(
            reinterpret_cast<const uint8_t*>(hdr) + desc->meta_offset);
        if (meta->session_id.load(std::memory_order_acquire) != 2) {
            throw std::runtime_error("session_id should be 2 after first resume, got " +
                                     std::to_string(meta->session_id.load(std::memory_order_acquire)));
        }
    }
    // Endpoint destroyed but should_unlink_=false (was not fresh create), shm persists

    // ---- Provider 3: resumes again, session_id should be 3 ----
    {
        lpipe::internal::Provider ep(defs, 1, shm_name);
        const lpipe::internal::ShmHeader* hdr = ep.header();
        auto* desc = reinterpret_cast<const lpipe::internal::AttributeDesc*>(
            reinterpret_cast<const uint8_t*>(hdr) + sizeof(lpipe::internal::ShmHeader));
        auto* meta = reinterpret_cast<const lpipe::internal::AttributeMeta*>(
            reinterpret_cast<const uint8_t*>(hdr) + desc->meta_offset);
        if (meta->session_id.load(std::memory_order_acquire) != 3) {
            throw std::runtime_error("session_id should be 3 after second resume, got " +
                                     std::to_string(meta->session_id.load(std::memory_order_acquire)));
        }
    }
}

// ====================================================================
// Name-based API tests
// ====================================================================

// -----------------------------------------------------------------
// Test na: Name-based write/read
//
// Provider writes by name, then reads back by name.
// -----------------------------------------------------------------
static void test_name_based_write_read() {
    const char* shm_name = unique_name("name_basic");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA, kDefB};
    lpipe::internal::Provider ep(defs, 2, shm_name);

    // Write by name
    DataA a{42};
    lpipe::Error err = ep.write_by_name("data_a", a);
    if (err != lpipe::Error::Ok) throw std::runtime_error("write_by_name failed");

    DataB b{123, 456};
    err = ep.write_by_name("data_b", b);
    if (err != lpipe::Error::Ok) throw std::runtime_error("write_by_name data_b failed");

    // Read back by name
    DataA ra{}; uint8_t ca = 0;
    err = ep.read_by_name("data_a", ra, nullptr, &ca);
    if (err != lpipe::Error::Ok) throw std::runtime_error("read_by_name failed");
    if (ra.value != 42) throw std::runtime_error("read_by_name data mismatch");

    DataB rb{}; uint8_t cb = 0;
    err = ep.read_by_name("data_b", rb, nullptr, &cb);
    if (err != lpipe::Error::Ok) throw std::runtime_error("read_by_name data_b failed");
    if (rb.id != 123 || rb.timestamp != 456) throw std::runtime_error("read_by_name data_b mismatch");
}

// -----------------------------------------------------------------
// Test nb: Name-based read with counter
// -----------------------------------------------------------------
static void test_name_based_read_with_counter() {
    const char* shm_name = unique_name("name_counter");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    DataA a{100};
    lpipe::Error err = ep.write_by_name("data_a", a);
    if (err != lpipe::Error::Ok) throw std::runtime_error("write failed");

    DataA ra{}; uint8_t counter = 0;
    err = ep.read_by_name("data_a", ra, nullptr, &counter);
    if (err != lpipe::Error::Ok) throw std::runtime_error("read failed");
    if (counter != 1) throw std::runtime_error("expected counter 1, got " + std::to_string(counter));
}

// -----------------------------------------------------------------
// Test nc: Invalid name returns InvalidArg
// -----------------------------------------------------------------
static void test_name_based_invalid_name() {
    const char* shm_name = unique_name("name_invalid");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    DataA d{99};

    // Non-existent name
    lpipe::Error err = ep.write_by_name("nonexistent", d);
    if (err != lpipe::Error::InvalidArg) {
        throw std::runtime_error("expected InvalidArg for unknown name, got " +
                                 std::string(lpipe::error_string(err)));
    }

    err = ep.read_by_name("nonexistent", d);
    if (err != lpipe::Error::InvalidArg) {
        throw std::runtime_error("expected InvalidArg for unknown name on read");
    }

    // Null name
    err = ep.write_by_name(nullptr, d);
    if (err != lpipe::Error::InvalidArg) {
        throw std::runtime_error("expected InvalidArg for null name");
    }

    err = ep.read_by_name(nullptr, d);
    if (err != lpipe::Error::InvalidArg) {
        throw std::runtime_error("expected InvalidArg for null name on read");
    }

    // Empty name
    err = ep.write_by_name("", d);
    if (err != lpipe::Error::InvalidArg) {
        throw std::runtime_error("expected InvalidArg for empty name");
    }
}

// -----------------------------------------------------------------
// Test nd: index_of lookup
// -----------------------------------------------------------------
static void test_index_of() {
    const char* shm_name = unique_name("index_of");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA, kDefB};
    lpipe::internal::Provider ep(defs, 2, shm_name);

    uint32_t idx = ep.index_of("data_a");
    if (idx != 0) throw std::runtime_error("expected index 0 for data_a, got " + std::to_string(idx));

    idx = ep.index_of("data_b");
    if (idx != 1) throw std::runtime_error("expected index 1 for data_b, got " + std::to_string(idx));

    idx = ep.index_of("nonexistent");
    if (idx != UINT32_MAX) throw std::runtime_error("expected UINT32_MAX for unknown name");
}

// -----------------------------------------------------------------
// Test ne: Consumer write_by_name denied
// -----------------------------------------------------------------
static void test_consumer_write_by_name_denied() {
    const char* shm_name = unique_name("name_denied");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};

    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Consumer ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::internal::Endpoint ep(defs, 1, lpipe::internal::Role::Consumer, shm_name);
        DataA d{99};
        lpipe::Error err = ep.write_by_name("data_a", d);
        if (err != lpipe::Error::AccessDenied) {
            fprintf(stderr, "expected AccessDenied, got %s\n", lpipe::error_string(err));
            _exit(1);
        }
        _exit(0);
    }

    // ---- PARENT: Provider ----
    close(pipefd[0]);
    {
        lpipe::internal::Provider ep(defs, 1, shm_name);

        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        int status = 0;
        if (!wait_for_child(pid, 10, &status)) throw std::runtime_error("child timed out");
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child failed with exit code " + std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// -----------------------------------------------------------------
// Test nf: Name-based with multiple attributes
// -----------------------------------------------------------------
static void test_name_based_multiple_attrs() {
    const char* shm_name = unique_name("name_multi");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA, kDefB, kDefC};
    lpipe::internal::Provider ep(defs, 3, shm_name);

    // Write to all three by name
    DataA a{10};
    DataB b{20, 200};
    DataC c{30, 300};

    if (ep.write_by_name("data_a", a) != lpipe::Error::Ok) throw std::runtime_error("write data_a failed");
    if (ep.write_by_name("data_b", b) != lpipe::Error::Ok) throw std::runtime_error("write data_b failed");
    if (ep.write_by_name("data_c", c) != lpipe::Error::Ok) throw std::runtime_error("write data_c failed");

    // Read back by name
    DataA ra{}; ep.read_by_name("data_a", ra);
    DataB rb{}; ep.read_by_name("data_b", rb);
    DataC rc{}; ep.read_by_name("data_c", rc);

    if (ra.value != 10) throw std::runtime_error("data_a value mismatch");
    if (rb.id != 20 || rb.timestamp != 200) throw std::runtime_error("data_b mismatch");
    if (rc.seq != 30 || rc.value != 300) throw std::runtime_error("data_c mismatch");
}

// ====================================================================
// Test li: Provider never blocked
//
// Write more than max_records * 2 records without reading.
// All writes should succeed (no BufferFull).
// ====================================================================
static void test_provider_never_blocked() {
    const char* shm_name = unique_name("noblock");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    constexpr uint32_t WRITES = kTestMaxRecords * 3;

    lpipe::internal::Provider ep(defs, 1, shm_name);

    for (uint32_t i = 0; i < WRITES; i++) {
        DataA a{static_cast<uint64_t>(i)};
        lpipe::Error err = ep.write(0, a);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("write failed at " + std::to_string(i) +
                                     ": " + lpipe::error_string(err));
        }
    }
}

// ====================================================================
// Test lj: Slow Consumer catch-up
//
// Provider writes max_records * 3 records rapidly. Consumer then opens
// and reads — the first read triggers catch-up and returns the oldest
// available data (the last max_records written).
// ====================================================================
static void test_slow_consumer_catchup() {
    const char* shm_name = unique_name("slowcatch");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};

    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Consumer ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::internal::Consumer ep(defs, 1, shm_name);

        // Read all available records — should read exactly max_records
        // (others were overwritten by the rapid writes)
        uint32_t count = 0;
        while (true) {
            DataA a{};
            lpipe::Error err = ep.read(0, a);
            if (err == lpipe::Error::BufferEmpty) break;
            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "C: read %d: %s\n", count, lpipe::error_string(err));
                _exit(1);
            }
            count++;
        }

        // We should have read exactly max_records (the last ones)
        if (count != kTestMaxRecords) {
            fprintf(stderr, "C: expected %u records, got %u\n",
                    static_cast<unsigned>(kTestMaxRecords),
                    static_cast<unsigned>(count));
            _exit(2);
        }
        _exit(0);
    }

    // ---- PARENT: Provider ----
    close(pipefd[0]);
    {
        lpipe::internal::Provider ep(defs, 1, shm_name);

        // Write max_records * 3 records rapidly
        for (uint32_t i = 0; i < kTestMaxRecords * 3; i++) {
            DataA a{static_cast<uint64_t>(i)};
            ep.write(0, a);
        }

        // Signal Consumer to start reading
        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        int status = 0;
        if (!wait_for_child(pid, 10, &status)) throw std::runtime_error("child timed out");
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child failed with exit code " +
                                     std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Iteration 3 — Rvalue write tests
// ====================================================================

// -----------------------------------------------------------------
// Test ra: Rvalue write compiles
// -----------------------------------------------------------------
static void test_rvalue_write_compiles() {
    const char* shm_name = unique_name("rvwrite");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    // Temporary rvalue write
    lpipe::Error err = ep.write(0, DataA{42});
    if (err != lpipe::Error::Ok) throw std::runtime_error("rvalue write failed");

    // Verify data was written
    DataA ra{};
    err = ep.read(0, ra);
    if (err != lpipe::Error::Ok) throw std::runtime_error("read after rvalue write failed");
    if (ra.value != 42) throw std::runtime_error("data mismatch after rvalue write");
}

// -----------------------------------------------------------------
// Test rb: Rvalue write by name
// -----------------------------------------------------------------
static void test_rvalue_write_by_name() {
    const char* shm_name = unique_name("rvname");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    lpipe::Error err = ep.write_by_name("data_a", DataA{99});
    if (err != lpipe::Error::Ok) throw std::runtime_error("rvalue write_by_name failed");

    DataA ra{};
    err = ep.read_by_name("data_a", ra);
    if (err != lpipe::Error::Ok) throw std::runtime_error("read_by_name after rvalue write failed");
    if (ra.value != 99) throw std::runtime_error("data mismatch after rvalue write_by_name");
}

// -----------------------------------------------------------------
// Test rc: Rvalue write with std::move
// -----------------------------------------------------------------
static void test_rvalue_write_moved() {
    const char* shm_name = unique_name("rvmove");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    DataA a{10};
    lpipe::Error err = ep.write(0, std::move(a));
    if (err != lpipe::Error::Ok) throw std::runtime_error("moved write failed");

    DataA ra{};
    err = ep.read(0, ra);
    if (err != lpipe::Error::Ok) throw std::runtime_error("read after moved write failed");
    if (ra.value != 10) throw std::runtime_error("data mismatch after moved write");
}

// -----------------------------------------------------------------
// Test rd: Rvalue write vs const-ref write — same data
// -----------------------------------------------------------------
static void test_rvalue_vs_constref_write() {
    const char* shm_name = unique_name("rvvsc");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA, kDefB};
    lpipe::internal::Provider ep(defs, 2, shm_name);

    // Write via const ref on attr 0
    DataA a_const{100};
    ep.write(0, a_const);

    // Write via rvalue on attr 0
    ep.write(0, DataA{200});

    // Write via const ref on attr 1
    DataB b_const{1, 1000};
    ep.write(1, b_const);

    // Write via rvalue on attr 1
    ep.write(1, DataB{2, 2000});

    // Read attr 0 twice
    DataA ra0{}, ra1{};
    ep.read(0, ra0);
    ep.read(0, ra1);
    if (ra0.value != 100) throw std::runtime_error("const-ref attr0 first value mismatch");
    if (ra1.value != 200) throw std::runtime_error("rvalue attr0 second value mismatch");

    // Read attr 1 twice
    DataB rb0{}, rb1{};
    ep.read(1, rb0);
    ep.read(1, rb1);
    if (rb0.id != 1 || rb0.timestamp != 1000) throw std::runtime_error("const-ref attr1 mismatch");
    if (rb1.id != 2 || rb1.timestamp != 2000) throw std::runtime_error("rvalue attr1 mismatch");
}

// -----------------------------------------------------------------
// Test re: Rvalue write on Consumer returns AccessDenied
// -----------------------------------------------------------------
static void test_consumer_rvalue_write_denied() {
    const char* shm_name = unique_name("rvdeny");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};

    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::internal::Endpoint ep(defs, 1, lpipe::internal::Role::Consumer, shm_name);
        // Rvalue write on Consumer (via internal::Endpoint)
        lpipe::Error err = ep.write(0, DataA{99});
        if (err != lpipe::Error::AccessDenied) {
            fprintf(stderr, "expected AccessDenied, got %s\n", lpipe::error_string(err));
            _exit(1);
        }
        _exit(0);
    }

    close(pipefd[0]);
    {
        lpipe::internal::Provider ep(defs, 1, shm_name);
        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        int status = 0;
        if (!wait_for_child(pid, 10, &status)) throw std::runtime_error("child timed out");
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child failed with exit code " + std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Iteration 3 — Smart pointer read tests
// ====================================================================

// -----------------------------------------------------------------
// Test sa: read_ptr returns unique_ptr on success
// -----------------------------------------------------------------
static void test_read_ptr_success() {
    const char* shm_name = unique_name("ptrok");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    DataA a{42};
    ep.write(0, a);

    auto ptr = ep.read_ptr<DataA>(0);
    if (!ptr) throw std::runtime_error("read_ptr returned nullptr on non-empty buffer");
    if (ptr->value != 42) throw std::runtime_error("read_ptr data mismatch");
}

// -----------------------------------------------------------------
// Test sb: read_ptr returns nullptr on empty
// -----------------------------------------------------------------
static void test_read_ptr_empty() {
    const char* shm_name = unique_name("ptrempty");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    auto ptr = ep.read_ptr<DataA>(0);
    if (ptr) throw std::runtime_error("read_ptr should return nullptr on empty buffer");
}

// -----------------------------------------------------------------
// Test sc: read_ptr data integrity
// -----------------------------------------------------------------
static void test_read_ptr_data_integrity() {
    const char* shm_name = unique_name("ptrint");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    constexpr int N = 5;
    lpipe::internal::Provider ep(defs, 1, shm_name);

    for (int i = 0; i < N; i++) {
        ep.write(0, DataA{static_cast<uint64_t>(i * 100)});
    }

    for (int i = 0; i < N; i++) {
        auto ptr = ep.read_ptr<DataA>(0);
        if (!ptr) throw std::runtime_error("read_ptr returned nullptr at index " + std::to_string(i));
        if (ptr->value != static_cast<uint64_t>(i * 100)) {
            throw std::runtime_error("data mismatch at " + std::to_string(i) + ": expected " +
                                     std::to_string(i * 100) + ", got " + std::to_string(ptr->value));
        }
    }
}

// -----------------------------------------------------------------
// Test sd: read_ptr counter output
// -----------------------------------------------------------------
static void test_read_ptr_counter() {
    const char* shm_name = unique_name("ptrcnt");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    ep.write(0, DataA{42});

    uint64_t ts = 0;
    uint8_t counter = 0;
    auto ptr = ep.read_ptr<DataA>(0, &ts, &counter);
    if (!ptr) throw std::runtime_error("read_ptr returned nullptr");
    if (ptr->value != 42) throw std::runtime_error("read_ptr data mismatch");
    if (counter != 1) throw std::runtime_error("expected counter 1, got " + std::to_string(counter));
    if (ts == 0) throw std::runtime_error("timestamp should be non-zero");
}

// -----------------------------------------------------------------
// Test se/ssf: read_ptr by name
// -----------------------------------------------------------------
static void test_read_ptr_by_name() {
    const char* shm_name = unique_name("ptrname");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA, kDefB};
    lpipe::internal::Provider ep(defs, 2, shm_name);

    // Write data
    ep.write_by_name("data_a", DataA{77});
    ep.write_by_name("data_b", DataB{10, 20});

    // Read data_a by name
    auto ptr_a = ep.read_ptr_by_name<DataA>("data_a");
    if (!ptr_a) throw std::runtime_error("read_ptr_by_name returned nullptr");
    if (ptr_a->value != 77) throw std::runtime_error("read_ptr_by_name data_a mismatch");

    // Read data_b by name
    auto ptr_b = ep.read_ptr_by_name<DataB>("data_b");
    if (!ptr_b) throw std::runtime_error("read_ptr_by_name data_b returned nullptr");
    if (ptr_b->id != 10 || ptr_b->timestamp != 20) throw std::runtime_error("read_ptr_by_name data_b mismatch");

    // Unknown name returns nullptr
    auto ptr_unk = ep.read_ptr_by_name<DataA>("nonexistent");
    if (ptr_unk) throw std::runtime_error("read_ptr_by_name should return nullptr for unknown name");
}

// -----------------------------------------------------------------
// Test si: read_ptr with Error* discriminates
// -----------------------------------------------------------------
static void test_read_ptr_with_error() {
    const char* shm_name = unique_name("ptrerr");
    ShmCleanup _cleanup(shm_name);

    const lpipe::AttributeDef defs[] = {kDefA};
    lpipe::internal::Provider ep(defs, 1, shm_name);

    // Test on empty buffer
    lpipe::Error err = lpipe::Error::Ok;
    auto ptr = ep.read_ptr<DataA>(0, &err);
    if (ptr) throw std::runtime_error("should return nullptr on empty");
    if (err != lpipe::Error::BufferEmpty) {
        throw std::runtime_error("expected BufferEmpty, got " + std::string(lpipe::error_string(err)));
    }

    // Test on non-empty buffer
    ep.write(0, DataA{42});
    err = lpipe::Error::Ok;
    ptr = ep.read_ptr<DataA>(0, &err);
    if (!ptr) throw std::runtime_error("should return valid ptr on data");
    if (err != lpipe::Error::Ok) throw std::runtime_error("expected Ok, got " + std::string(lpipe::error_string(err)));
    if (ptr->value != 42) throw std::runtime_error("data mismatch");
}

// ====================================================================
// Main
// ====================================================================
int main() {
    fprintf(stderr, "=== test_integration ===\n");

    TEST("Provider writes, Consumer reads")           { test_provider_writes_consumer_reads(); } ENDTEST();
    TEST("Consumer cannot write")                     { test_consumer_cannot_write(); } ENDTEST();
    TEST("Provider can read own data")                { test_provider_reads_own_data(); } ENDTEST();
    TEST("Duplicate Provider prevented")              { test_duplicate_provider_prevented(); } ENDTEST();
    TEST("Crash recovery — Provider restart")         { test_crash_recovery(); } ENDTEST();
    TEST("Multi-config Consumer")                     { test_multi_config_consumer(); } ENDTEST();
    TEST("Layout mismatch detection")                 { test_layout_mismatch(); } ENDTEST();
    TEST("Version mismatch detection")                { test_version_mismatch(); } ENDTEST();
    TEST("Bounds checking")                           { test_bounds_checking(); } ENDTEST();
    TEST("Accessors (role, count, header)")           { test_accessors(); } ENDTEST();
    TEST("AttributeMeta session_id increment")        { test_session_id_increment(); } ENDTEST();
    // Iteration 1 tests
    TEST("Provider never blocked")                    { test_provider_never_blocked(); } ENDTEST();
    TEST("Slow Consumer catch-up")                    { test_slow_consumer_catchup(); } ENDTEST();

    // Iteration 2 — name-based API tests
    TEST("Name-based write/read")                     { test_name_based_write_read(); } ENDTEST();
    TEST("Name-based read with counter")              { test_name_based_read_with_counter(); } ENDTEST();
    TEST("Invalid name returns InvalidArg")           { test_name_based_invalid_name(); } ENDTEST();
    TEST("index_of lookup")                           { test_index_of(); } ENDTEST();
    TEST("Consumer write_by_name denied")             { test_consumer_write_by_name_denied(); } ENDTEST();
    TEST("Name-based with multiple attributes")       { test_name_based_multiple_attrs(); } ENDTEST();

    // Iteration 3 — rvalue write tests
    TEST("Rvalue write compiles")                     { test_rvalue_write_compiles(); } ENDTEST();
    TEST("Rvalue write by name")                      { test_rvalue_write_by_name(); } ENDTEST();
    TEST("Rvalue write with std::move")               { test_rvalue_write_moved(); } ENDTEST();
    TEST("Rvalue vs const-ref write")                 { test_rvalue_vs_constref_write(); } ENDTEST();
    TEST("Consumer rvalue write denied")              { test_consumer_rvalue_write_denied(); } ENDTEST();

    // Iteration 3 — smart pointer read tests
    TEST("read_ptr success")                          { test_read_ptr_success(); } ENDTEST();
    TEST("read_ptr empty")                            { test_read_ptr_empty(); } ENDTEST();
    TEST("read_ptr data integrity")                   { test_read_ptr_data_integrity(); } ENDTEST();
    TEST("read_ptr counter output")                   { test_read_ptr_counter(); } ENDTEST();
    TEST("read_ptr by name")                          { test_read_ptr_by_name(); } ENDTEST();
    TEST("read_ptr with Error*")                      { test_read_ptr_with_error(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
