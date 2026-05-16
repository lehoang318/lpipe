// ==========================================================================
// test_integration.cpp — Owner/Reader model integration tests
//
// Tests the Endpoint API with the Owner/Reader model:
//   - Owner: creates/owns shm, writes ALL interfaces, can also read
//   - Reader: opens existing shm, reads ALL interfaces (cannot write)
//
// Key testing patterns:
//   1. Fork-based: parent keeps Endpoint alive, child reads/writes, _exit(0)
//   2. Dead Owner persistence: Owner child _exit()s (no destructor), shm persists
//   3. Single-process: Endpoint kept alive in a single scope
// ==========================================================================

#include "lpipe/endpoint.hpp"
#include "lpipe/common.hpp"
#include "lpipe/shm.hpp"
#include "lpipe/error.hpp"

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
// -----------------------------------------------------------------
template<typename T>
static lpipe::Error read_with_retry(lpipe::Endpoint& ep, uint32_t index, T& data,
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
// Helper: write with retry on BufferFull
// -----------------------------------------------------------------
template<typename T>
static lpipe::Error write_with_retry(lpipe::Endpoint& ep, uint32_t index,
                                      const T& data, int max_retries = 2000) {
    for (int i = 0; i < max_retries; i++) {
        lpipe::Error err = ep.write(index, data);
        if (err != lpipe::Error::BufferFull) {
            return err;
        }
        std::this_thread::yield();
    }
    return lpipe::Error::BufferFull;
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

static const lpipe::InterfaceDef kDefA = {
    "data_a",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::RecordHeader) + sizeof(DataA)),
    static_cast<uint32_t>(alignof(DataA))
};

static const lpipe::InterfaceDef kDefB = {
    "data_b",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::RecordHeader) + sizeof(DataB)),
    static_cast<uint32_t>(alignof(DataB))
};

static const lpipe::InterfaceDef kDefC = {
    "data_c",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::RecordHeader) + sizeof(DataC)),
    static_cast<uint32_t>(alignof(DataC))
};

// ====================================================================
// Test 1: Owner writes, Reader reads
//
// Parent=Owner writes N records on 2 interfaces while holding shm.
// Child=Reader reads N records from both interfaces.
// ====================================================================
static void test_owner_writes_reader_reads() {
    const char* shm_name = unique_name("basic");
    ShmCleanup _cleanup(shm_name);
    constexpr int N = 50;

    const lpipe::InterfaceDef defs[] = {kDefA, kDefB};
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Reader ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::Endpoint ep(defs, 2, lpipe::Role::Reader, shm_name);

        for (int i = 0; i < N; i++) {
            DataA a{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 0, a, 5000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "R: read itf0 %d: %s\n", i, lpipe::error_string(err)); _exit(1); }
            if (a.value != static_cast<uint64_t>(i * 10)) { _exit(2); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { _exit(3); }
        }
        for (int i = 0; i < N; i++) {
            DataB b{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 1, b, 5000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "R: read itf1 %d: %s\n", i, lpipe::error_string(err)); _exit(4); }
            if (b.id != static_cast<uint64_t>(i) || b.timestamp != static_cast<uint64_t>(i * 100)) { _exit(5); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { _exit(6); }
        }
        _exit(0);
    }

    // ---- PARENT: Owner — keep alive until child finishes ----
    close(pipefd[0]);
    {
        lpipe::Endpoint ep(defs, 2, lpipe::Role::Owner, shm_name);

        // Write N records on both interfaces
        for (int i = 0; i < N; i++) {
            DataA a{static_cast<uint64_t>(i * 10)};
            lpipe::Error err = write_with_retry(ep, 0, a, 10000);
            if (err != lpipe::Error::Ok) throw std::runtime_error("O: write itf0 failed at " + std::to_string(i));
            DataB b{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 100)};
            err = write_with_retry(ep, 1, b, 10000);
            if (err != lpipe::Error::Ok) throw std::runtime_error("O: write itf1 failed at " + std::to_string(i));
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
// Test 2: Reader cannot write
//
// Create a Reader and call write() → AccessDenied.
// ====================================================================
static void test_reader_cannot_write() {
    const char* shm_name = unique_name("rdonly");
    ShmCleanup _cleanup(shm_name);

    const lpipe::InterfaceDef defs[] = {kDefA};
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Reader ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::Endpoint ep(defs, 1, lpipe::Role::Reader, shm_name);
        DataA d{99};
        lpipe::Error err = ep.write(0, d);
        if (err != lpipe::Error::AccessDenied) {
            fprintf(stderr, "R: expected AccessDenied, got %s\n", lpipe::error_string(err));
            _exit(1);
        }
        _exit(0);
    }

    // ---- PARENT: Owner (kept alive until child finishes) ----
    close(pipefd[0]);
    {
        lpipe::Endpoint ep(defs, 1, lpipe::Role::Owner, shm_name);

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
// Test 3: Owner can read own data
//
// Owner writes then immediately reads back (single process, no Reader).
// ====================================================================
static void test_owner_reads_own_data() {
    const char* shm_name = unique_name("selfread");
    ShmCleanup _cleanup(shm_name);

    const lpipe::InterfaceDef defs[] = {kDefA};
    constexpr int N = 10;

    lpipe::Endpoint ep(defs, 1, lpipe::Role::Owner, shm_name);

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
// Test 4: Duplicate Owner prevented
//
// Parent=Owner creates shm. Child tries to create another Owner
// on same config → throws ShmLockFailed (fcntl lock prevents it).
// ====================================================================
static void test_duplicate_owner_prevented() {
    const char* shm_name = unique_name("dupe");
    ShmCleanup _cleanup(shm_name);

    const lpipe::InterfaceDef defs[] = {kDefA};
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: try to become Owner while parent holds the lock ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        try {
            lpipe::Endpoint ep(defs, 1, lpipe::Role::Owner, shm_name);
            fprintf(stderr, "C: unexpectedly became Owner\n");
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

    // ---- PARENT: Owner (holds the fcntl lock) ----
    close(pipefd[0]);
    {
        lpipe::Endpoint ep(defs, 1, lpipe::Role::Owner, shm_name);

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
// Test 5: Crash recovery — Owner restart
//
// Owner 1 writes 10 records, _exit(0) simulating a crash (no destructor,
// so shm persists). Reader opens, starts draining old data. Meanwhile,
// Owner 2 (resume) writes 5 new records. Reader drains old then new,
// verifying counter restart.
// ====================================================================
static void test_crash_recovery() {
    const char* shm_name = unique_name("crash");
    ShmCleanup _cleanup(shm_name);

    const lpipe::InterfaceDef defs[] = {kDefA, kDefB};

    // === Phase 1: Owner 1 creates shm, writes 10 records ===
    pid_t pid_o1 = fork();
    if (pid_o1 < 0) throw std::runtime_error("fork failed");

    if (pid_o1 == 0) {
        lpipe::Endpoint ep(defs, 2, lpipe::Role::Owner, shm_name);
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
    { int s; if (!wait_for_child(pid_o1, 10, &s)) throw std::runtime_error("O1 timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("O1 failed"); }

    // === Phase 2: Reader opens, drains old-session data ===
    pid_t pid_recv = fork();
    if (pid_recv < 0) throw std::runtime_error("fork failed");

    if (pid_recv == 0) {
        lpipe::Endpoint ep(defs, 2, lpipe::Role::Reader, shm_name);

        // Read 10 old-session records from itf0 (session 1, counters 1..10)
        for (int i = 0; i < 10; i++) {
            DataA a{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 0, a, 5000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "R: old %d: %s\n", i, lpipe::error_string(err)); _exit(1); }
            if (a.value != static_cast<uint64_t>(i * 10)) { _exit(2); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { _exit(3); }
        }

        // Drain old itf1 records
        for (int i = 0; i < 5; i++) {
            DataB b{};
            lpipe::Error err = read_with_retry(ep, 1, b, 5000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "R: old itf1 %d: %s\n", i, lpipe::error_string(err)); _exit(7); }
            if (b.id != static_cast<uint64_t>(i)) { _exit(8); }
        }

        // Wait for Owner 2's new records (session 2, counters 1..5)
        for (int i = 0; i < 5; i++) {
            DataA a{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 0, a, 10000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "R: new %d: %s\n", i, lpipe::error_string(err)); _exit(4); }
            uint64_t exp = static_cast<uint64_t>(999 - i);
            if (a.value != exp) { _exit(5); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { _exit(6); }
        }

        _exit(0);
    }

    // Give Reader a head start so it's in read_with_retry for phase 3
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // === Phase 3: Owner 2 resumes (existing shm), writes 5 records ===
    pid_t pid_o2 = fork();
    if (pid_o2 < 0) throw std::runtime_error("fork failed");

    if (pid_o2 == 0) {
        lpipe::Endpoint ep(defs, 2, lpipe::Role::Owner, shm_name);
        for (int i = 0; i < 5; i++) {
            DataA a{static_cast<uint64_t>(999 - i)};
            if (write_with_retry(ep, 0, a, 10000) != lpipe::Error::Ok) { _exit(1); }
        }
        _exit(0);
    }
    { int s; if (!wait_for_child(pid_o2, 10, &s)) throw std::runtime_error("O2 timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("O2 failed"); }

    // Wait for Reader
    int status_r = 0;
    if (!wait_for_child(pid_recv, 15, &status_r)) throw std::runtime_error("receiver timed out");
    if (!WIFEXITED(status_r) || WEXITSTATUS(status_r) != 0) {
        throw std::runtime_error("receiver failed: exit " + std::to_string(WEXITSTATUS(status_r)));
    }
}

// ====================================================================
// Test 6: Multi-config Reader
//
// Two separate shm segments, each with its own Owner.
// One Reader reads from both segments.
//
// Strategy: signal both Owners to write, wait for them to finish
// (_exit → shm persists), then create the Reader and read.
// ====================================================================
static void test_multi_config_reader() {
    char shm_a_buf[64], shm_b_buf[64];
    const char* shm_a = unique_name_buf("mca", shm_a_buf, sizeof(shm_a_buf));
    const char* shm_b = unique_name_buf("mcb", shm_b_buf, sizeof(shm_b_buf));
    ShmCleanup _cleanup_a(shm_a);
    ShmCleanup _cleanup_b(shm_b);

    const lpipe::InterfaceDef defs_a[] = {kDefA, kDefB};
    const lpipe::InterfaceDef defs_b[] = {kDefC};
    constexpr int N = 20;

    // Sync pipes: one per Owner
    int pipe_a[2], pipe_b[2];
    if (pipe(pipe_a) != 0 || pipe(pipe_b) != 0) throw std::runtime_error("pipe failed");

    // ---- Fork Owner A ----
    pid_t pid_owner_a = fork();
    if (pid_owner_a < 0) throw std::runtime_error("fork failed");

    if (pid_owner_a == 0) {
        close(pipe_a[1]); close(pipe_b[0]); close(pipe_b[1]);
        char sig;
        if (read(pipe_a[0], &sig, 1) != 1) _exit(10);
        close(pipe_a[0]);

        lpipe::Endpoint ep(defs_a, 2, lpipe::Role::Owner, shm_a);
        for (int i = 0; i < N; i++) {
            DataA a{static_cast<uint64_t>(i * 10)};
            if (write_with_retry(ep, 0, a, 10000) != lpipe::Error::Ok) _exit(1);
            DataB b{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 100)};
            if (write_with_retry(ep, 1, b, 10000) != lpipe::Error::Ok) _exit(2);
        }
        _exit(0);
    }

    // ---- Fork Owner B ----
    pid_t pid_owner_b = fork();
    if (pid_owner_b < 0) throw std::runtime_error("fork failed");

    if (pid_owner_b == 0) {
        close(pipe_b[1]); close(pipe_a[0]); close(pipe_a[1]);
        char sig;
        if (read(pipe_b[0], &sig, 1) != 1) _exit(10);
        close(pipe_b[0]);

        lpipe::Endpoint ep(defs_b, 1, lpipe::Role::Owner, shm_b);
        for (int i = 0; i < N; i++) {
            DataC c{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 5)};
            if (write_with_retry(ep, 0, c, 10000) != lpipe::Error::Ok) _exit(1);
        }
        _exit(0);
    }

    // ---- Parent: signal both, then read ----
    close(pipe_a[0]); close(pipe_b[0]);

    // Signal both Owners to write
    char sig = 'G';
    if (write(pipe_a[1], &sig, 1) != 1 || write(pipe_b[1], &sig, 1) != 1) {
        throw std::runtime_error("parent: pipe write failed");
    }

    // Wait for both Owners to finish (shm persists via _exit)
    {
        int s_a, s_b;
        if (!wait_for_child(pid_owner_a, 10, &s_a)) throw std::runtime_error("owner_a timed out");
        if (!wait_for_child(pid_owner_b, 10, &s_b)) throw std::runtime_error("owner_b timed out");
        if (!WIFEXITED(s_a) || WEXITSTATUS(s_a) != 0) throw std::runtime_error("owner_a failed");
        if (!WIFEXITED(s_b) || WEXITSTATUS(s_b) != 0) throw std::runtime_error("owner_b failed");
    }

    // Now open both segments as Reader (both shms guaranteed to exist)
    {
        lpipe::Endpoint ep_a(defs_a, 2, lpipe::Role::Reader, shm_a);
        lpipe::Endpoint ep_b(defs_b, 1, lpipe::Role::Reader, shm_b);

        // Read from config_a
        for (int i = 0; i < N; i++) {
            DataA a{}; uint8_t ca = 0;
            lpipe::Error err = read_with_retry(ep_a, 0, a, 5000, &ca);
            if (err != lpipe::Error::Ok) throw std::runtime_error("multi: itf0 fail " + std::to_string(i));
            if (a.value != static_cast<uint64_t>(i * 10)) throw std::runtime_error("multi: itf0 data " + std::to_string(i));

            DataB b{}; uint8_t cb = 0;
            err = read_with_retry(ep_a, 1, b, 5000, &cb);
            if (err != lpipe::Error::Ok) throw std::runtime_error("multi: itf1 fail " + std::to_string(i));
            if (b.id != static_cast<uint64_t>(i)) throw std::runtime_error("multi: itf1 data " + std::to_string(i));
        }

        // Read from config_b
        for (int i = 0; i < N; i++) {
            DataC c{}; uint8_t cc = 0;
            lpipe::Error err = read_with_retry(ep_b, 0, c, 5000, &cc);
            if (err != lpipe::Error::Ok) throw std::runtime_error("multi: itf2 fail " + std::to_string(i));
            if (c.seq != static_cast<uint64_t>(i) || c.value != static_cast<uint64_t>(i * 5))
                throw std::runtime_error("multi: itf2 data " + std::to_string(i));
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

    const lpipe::InterfaceDef defs_owner[] = {kDefA, kDefB};

    // Bad config: same interface count, but data_b has wrong record_size
    // Use a SMALLER record_size so the child's expected total_size
    // fits within the parent's shm (fstat passes), then the InterfaceDesc
    // validation catches the mismatch.
    lpipe::InterfaceDef defs_bad[2] = {kDefA, kDefB};
    defs_bad[1].record_size = kDefB.record_size - 8; // smaller than actual

    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Reader with wrong record_size ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        try {
            lpipe::Endpoint ep(defs_bad, 2, lpipe::Role::Reader, shm_name);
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

    // ---- PARENT: Owner with 2 interfaces ----
    close(pipefd[0]);
    {
        lpipe::Endpoint ep(defs_owner, 2, lpipe::Role::Owner, shm_name);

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
        lpipe::ShmRegion shm(shm_name, kTotalSize, lpipe::ShmRegion::Mode::CreateOnly);
        auto* hdr = static_cast<lpipe::ShmHeader*>(shm.data());
        hdr->magic = lpipe::LPIPE_MAGIC;
        hdr->version = 1;  // v1 (current is v2)
        hdr->interface_count = 1;
        hdr->initialized.store(1, std::memory_order_release);
        hdr->total_size = kTotalSize;
        // ShmRegion destructor does NOT unlink (CreateOnly has should_unlink_=false)
    }

    const lpipe::InterfaceDef defs[] = {kDefA};

    bool threw = false;
    try {
        lpipe::Endpoint ep(defs, 1, lpipe::Role::Owner, shm_name);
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

    const lpipe::InterfaceDef defs[] = {kDefA, kDefB};
    lpipe::Endpoint ep(defs, 2, lpipe::Role::Owner, shm_name);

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
// role(), count(), header() checks for both Owner and Reader.
// ====================================================================
static void test_accessors() {
    const char* shm_name = unique_name("access");
    ShmCleanup _cleanup(shm_name);

    const lpipe::InterfaceDef defs[] = {kDefA, kDefB};

    // Test Owner accessors — keep alive while Reader also accesses
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Reader accessors ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::Endpoint ep(defs, 2, lpipe::Role::Reader, shm_name);

        if (ep.role() != lpipe::Role::Reader) { fprintf(stderr, "Reader role() should be Reader\n"); _exit(1); }
        if (ep.count() != 2) { fprintf(stderr, "Reader count() should be 2\n"); _exit(2); }

        const lpipe::ShmHeader* hdr = ep.header();
        if (hdr == nullptr) { fprintf(stderr, "Reader header() null\n"); _exit(3); }
        if (hdr->magic != lpipe::LPIPE_MAGIC) { _exit(4); }
        if (hdr->version != lpipe::LPIPE_VERSION) { _exit(5); }
        if (hdr->interface_count != 2) { _exit(6); }
        if (hdr->initialized.load(std::memory_order_relaxed) != 1) { _exit(7); }

        _exit(0);
    }

    // ---- PARENT: Owner accessors (kept alive while child reads) ----
    close(pipefd[0]);
    {
        lpipe::Endpoint ep(defs, 2, lpipe::Role::Owner, shm_name);

        if (ep.role() != lpipe::Role::Owner) throw std::runtime_error("Owner role() should be Owner");
        if (ep.count() != 2) throw std::runtime_error("Owner count() should be 2");

        const lpipe::ShmHeader* hdr = ep.header();
        if (hdr == nullptr) throw std::runtime_error("header() returned null");
        if (hdr->magic != lpipe::LPIPE_MAGIC) throw std::runtime_error("header magic mismatch");
        if (hdr->version != lpipe::LPIPE_VERSION) throw std::runtime_error("header version mismatch");
        if (hdr->interface_count != 2) throw std::runtime_error("header interface_count mismatch");
        if (hdr->initialized.load(std::memory_order_relaxed) != 1) throw std::runtime_error("header initialized should be 1");
        if (hdr->owner_pid != static_cast<uint32_t>(getpid())) throw std::runtime_error("header owner_pid mismatch");

        // Signal child to check Reader accessors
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
// Test 11: InterfaceMeta session_id increments on Owner restart
//
// Owner 1 (forked, _exit) creates shm fresh → session_id=1.
// Owner 2 (parent) resumes → session_id=2.
// Owner 3 (parent) resumes → session_id=3.
// ====================================================================
static void test_session_id_increment() {
    const char* shm_name = unique_name("session");
    ShmCleanup _cleanup(shm_name);

    const lpipe::InterfaceDef defs[] = {kDefA};

    // ---- Owner 1: forks, creates shm fresh, verifies session_id=1 ----
    pid_t pid_o1 = fork();
    if (pid_o1 < 0) throw std::runtime_error("fork failed");

    if (pid_o1 == 0) {
        lpipe::Endpoint ep(defs, 1, lpipe::Role::Owner, shm_name);
        const lpipe::ShmHeader* hdr = ep.header();
        auto* desc = reinterpret_cast<const lpipe::InterfaceDesc*>(
            reinterpret_cast<const uint8_t*>(hdr) + sizeof(lpipe::ShmHeader));
        auto* meta = reinterpret_cast<const lpipe::InterfaceMeta*>(
            reinterpret_cast<const uint8_t*>(hdr) + desc->meta_offset);
        if (meta->session_id.load(std::memory_order_acquire) != 1) {
            fprintf(stderr, "O1: session_id should be 1, got %lu\n",
                    (unsigned long)meta->session_id.load(std::memory_order_acquire));
            _exit(1);
        }
        _exit(0); // shm persists (no destructor)
    }
    { int s; if (!wait_for_child(pid_o1, 10, &s)) throw std::runtime_error("O1 timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("O1 failed"); }

    // ---- Owner 2: resumes (existing shm), session_id should be 2 ----
    {
        lpipe::Endpoint ep(defs, 1, lpipe::Role::Owner, shm_name);
        const lpipe::ShmHeader* hdr = ep.header();
        auto* desc = reinterpret_cast<const lpipe::InterfaceDesc*>(
            reinterpret_cast<const uint8_t*>(hdr) + sizeof(lpipe::ShmHeader));
        auto* meta = reinterpret_cast<const lpipe::InterfaceMeta*>(
            reinterpret_cast<const uint8_t*>(hdr) + desc->meta_offset);
        if (meta->session_id.load(std::memory_order_acquire) != 2) {
            throw std::runtime_error("session_id should be 2 after first resume, got " +
                                     std::to_string(meta->session_id.load(std::memory_order_acquire)));
        }
    }
    // Endpoint destroyed but should_unlink_=false (was not fresh create), shm persists

    // ---- Owner 3: resumes again, session_id should be 3 ----
    {
        lpipe::Endpoint ep(defs, 1, lpipe::Role::Owner, shm_name);
        const lpipe::ShmHeader* hdr = ep.header();
        auto* desc = reinterpret_cast<const lpipe::InterfaceDesc*>(
            reinterpret_cast<const uint8_t*>(hdr) + sizeof(lpipe::ShmHeader));
        auto* meta = reinterpret_cast<const lpipe::InterfaceMeta*>(
            reinterpret_cast<const uint8_t*>(hdr) + desc->meta_offset);
        if (meta->session_id.load(std::memory_order_acquire) != 3) {
            throw std::runtime_error("session_id should be 3 after second resume, got " +
                                     std::to_string(meta->session_id.load(std::memory_order_acquire)));
        }
    }
}

// ====================================================================
// Main
// ====================================================================
int main() {
    fprintf(stderr, "=== test_integration ===\n");

    TEST("Owner writes, Reader reads")                { test_owner_writes_reader_reads(); } ENDTEST();
    TEST("Reader cannot write")                       { test_reader_cannot_write(); } ENDTEST();
    TEST("Owner can read own data")                   { test_owner_reads_own_data(); } ENDTEST();
    TEST("Duplicate Owner prevented")                 { test_duplicate_owner_prevented(); } ENDTEST();
    TEST("Crash recovery — Owner restart")            { test_crash_recovery(); } ENDTEST();
    TEST("Multi-config Reader")                       { test_multi_config_reader(); } ENDTEST();
    TEST("Layout mismatch detection")                 { test_layout_mismatch(); } ENDTEST();
    TEST("Version mismatch detection")                { test_version_mismatch(); } ENDTEST();
    TEST("Bounds checking")                           { test_bounds_checking(); } ENDTEST();
    TEST("Accessors (role, count, header)")           { test_accessors(); } ENDTEST();
    TEST("InterfaceMeta session_id increment")        { test_session_id_increment(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
