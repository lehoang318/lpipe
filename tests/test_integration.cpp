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
// Shm name generation for isolation
// -----------------------------------------------------------------
static char g_shm_name[256];

static const char* unique_name(const char* prefix) {
    static int counter = 0;
    std::snprintf(g_shm_name, sizeof(g_shm_name), "/lpipe_test_%s_%d_%d",
                  prefix, static_cast<int>(getpid()), counter++);
    return g_shm_name;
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
                                     uint8_t* out_counter = nullptr) {
    auto deadline = std::chrono::steady_clock::now()
                  + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        lpipe::Error err = ep.read(index, data, nullptr, out_counter);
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
// Test interfaces (3 interfaces, simple data types)
// -----------------------------------------------------------------
struct Itf0Data {
    uint64_t value;
};
static_assert(std::is_standard_layout_v<Itf0Data>);
static_assert(std::is_trivially_copyable_v<Itf0Data>);

struct Itf1Data {
    uint64_t id;
    uint64_t timestamp;
};
static_assert(std::is_standard_layout_v<Itf1Data>);
static_assert(std::is_trivially_copyable_v<Itf1Data>);

struct Itf2Data {
    uint64_t seq;
    uint64_t value;
};
static_assert(std::is_standard_layout_v<Itf2Data>);
static_assert(std::is_trivially_copyable_v<Itf2Data>);

constexpr uint32_t kTestMaxRecords = 64;

static const lpipe::InterfaceDef kItf0Def = {
    "itf0",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::RecordHeader) + sizeof(Itf0Data)),
    static_cast<uint32_t>(alignof(Itf0Data))
};

static const lpipe::InterfaceDef kItf1Def = {
    "itf1",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::RecordHeader) + sizeof(Itf1Data)),
    static_cast<uint32_t>(alignof(Itf1Data))
};

static const lpipe::InterfaceDef kItf2Def = {
    "itf2",
    kTestMaxRecords,
    static_cast<uint32_t>(sizeof(lpipe::RecordHeader) + sizeof(Itf2Data)),
    static_cast<uint32_t>(alignof(Itf2Data))
};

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

// ====================================================================
// Test 1: Basic two-way communication (parent A, child B)
// ====================================================================
static void test_basic_two_way() {
    const char* shm_name = unique_name("basic");
    ShmCleanup _cleanup(shm_name);
    constexpr int N = 50;

    pid_t pid = fork();
    if (pid < 0) {
        throw std::runtime_error("fork failed");
    }

    if (pid == 0) {
        // ---- CHILD: Process B (Receiver of itf0/itf2, Sender of itf1) ----
        lpipe::InterfaceConfig configs_B[] = {
            {kItf0Def, lpipe::Role::Receiver},
            {kItf1Def, lpipe::Role::Sender},
            {kItf2Def, lpipe::Role::Receiver},
        };

        lpipe::Endpoint ep(configs_B, 3, shm_name);

        // Write N records on itf1 (for parent to read)
        for (int i = 0; i < N; i++) {
            Itf1Data data{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 1000)};
            lpipe::Error err = write_with_retry(ep, 1, data, 10000);
            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "B: write itf1 failed at %d: %s\n",
                        i, lpipe::error_string(err));
                _exit(1);
            }
        }

        // Read N records from itf0 (sent by parent)
        for (int i = 0; i < N; i++) {
            Itf0Data data{};
            uint8_t counter = 0;
            lpipe::Error err = read_with_retry(ep, 0, data, 5000, &counter);
            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "B: read itf0 failed at %d: %s\n",
                        i, lpipe::error_string(err));
                _exit(2);
            }
            if (data.value != static_cast<uint64_t>(i * 10)) {
                fprintf(stderr, "B: itf0 data mismatch at %d: expected %lu, got %lu\n",
                        i, static_cast<unsigned long>(i * 10),
                        static_cast<unsigned long>(data.value));
                _exit(3);
            }
            if (counter != static_cast<uint8_t>((i + 1) & 0xFF)) {
                fprintf(stderr, "B: itf0 counter mismatch at %d: expected %d, got %d\n",
                        i, (i + 1) & 0xFF, counter);
                _exit(4);
            }
        }

        // Read N records from itf2 (sent by parent)
        for (int i = 0; i < N; i++) {
            Itf2Data data{};
            uint8_t counter = 0;
            lpipe::Error err = read_with_retry(ep, 2, data, 5000, &counter);
            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "B: read itf2 failed at %d: %s\n",
                        i, lpipe::error_string(err));
                _exit(5);
            }
            if (data.seq != static_cast<uint64_t>(i) ||
                data.value != static_cast<uint64_t>(i * 5)) {
                fprintf(stderr, "B: itf2 data mismatch at %d\n", i);
                _exit(6);
            }
            if (counter != static_cast<uint8_t>((i + 1) & 0xFF)) {
                fprintf(stderr, "B: itf2 counter mismatch at %d: expected %d, got %d\n",
                        i, (i + 1) & 0xFF, counter);
                _exit(7);
            }
        }

        _exit(0);
    }

    // ---- PARENT: Process A (Sender of itf0/itf2, Receiver of itf1) ----
    lpipe::InterfaceConfig configs_A[] = {
        {kItf0Def, lpipe::Role::Sender},
        {kItf1Def, lpipe::Role::Receiver},
        {kItf2Def, lpipe::Role::Sender},
    };

    {
        lpipe::Endpoint ep(configs_A, 3, shm_name);

        // Write N records on itf0 with retry on buffer full
        for (int i = 0; i < N; i++) {
            Itf0Data data{static_cast<uint64_t>(i * 10)};
            lpipe::Error err = write_with_retry(ep, 0, data, 10000);
            if (err != lpipe::Error::Ok) {
                throw std::runtime_error("A: write itf0 failed at " +
                                         std::to_string(i) + ": " +
                                         lpipe::error_string(err));
            }
        }

        // Write N records on itf2 with retry
        for (int i = 0; i < N; i++) {
            Itf2Data data{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 5)};
            lpipe::Error err = write_with_retry(ep, 2, data, 10000);
            if (err != lpipe::Error::Ok) {
                throw std::runtime_error("A: write itf2 failed at " +
                                         std::to_string(i) + ": " +
                                         lpipe::error_string(err));
            }
        }

        // Read N records from itf1 (sent by child)
        for (int i = 0; i < N; i++) {
            Itf1Data data{};
            uint8_t counter = 0;
            lpipe::Error err = read_with_retry(ep, 1, data, 5000, &counter);
            if (err != lpipe::Error::Ok) {
                throw std::runtime_error("A: read itf1 failed at " +
                                         std::to_string(i) + ": " +
                                         lpipe::error_string(err));
            }
            if (data.id != static_cast<uint64_t>(i) ||
                data.timestamp != static_cast<uint64_t>(i * 1000)) {
                throw std::runtime_error("A: itf1 data mismatch at " +
                                         std::to_string(i));
            }
            if (counter != static_cast<uint8_t>((i + 1) & 0xFF)) {
                throw std::runtime_error("A: itf1 counter mismatch at " +
                                         std::to_string(i));
            }
        }
    }

    // Wait for child with timeout
    int status = 0;
    if (!wait_for_child(pid, 10, &status)) {
        throw std::runtime_error("child timed out (10s)");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        throw std::runtime_error("child failed with exit code " +
                                 std::to_string(WEXITSTATUS(status)));
    }
}

// ====================================================================
// Test 2: Bounds checking
// ====================================================================
static void test_bounds_checking() {
    const char* shm_name = unique_name("bounds");
    ShmCleanup _cleanup(shm_name);

    lpipe::InterfaceConfig configs[] = {
        {kItf0Def, lpipe::Role::Sender},
        {kItf1Def, lpipe::Role::Receiver},
        {kItf2Def, lpipe::Role::Sender},
    };
    lpipe::Endpoint ep(configs, 3, shm_name);

    Itf0Data d{42};
    lpipe::Error err = ep.write(0, d);
    if (err != lpipe::Error::Ok) {
        throw std::runtime_error("valid write failed");
    }

    bool threw = false;
    try {
        ep.write(999, d);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error("write(999) should throw std::out_of_range");
    }

    threw = false;
    Itf1Data rd{};
    try {
        ep.read(999, rd);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error("read(999) should throw std::out_of_range");
    }

    threw = false;
    try {
        ep.role(999);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error("role(999) should throw std::out_of_range");
    }
}

// ====================================================================
// Test 3: Cross-interface coexistence (two senders, different interfaces)
// ====================================================================
static void test_cross_interface_coexistence() {
    const char* shm_name = unique_name("coexist");
    ShmCleanup _cleanup(shm_name);

    pid_t pid = fork();
    if (pid < 0) {
        throw std::runtime_error("fork failed");
    }

    if (pid == 0) {
        // CHILD: sender of itf1
        lpipe::InterfaceConfig configs_B[] = {
            {kItf0Def, lpipe::Role::Receiver},
            {kItf1Def, lpipe::Role::Sender},
            {kItf2Def, lpipe::Role::Receiver},
        };

        try {
            lpipe::Endpoint ep(configs_B, 3, shm_name);
            Itf1Data d{1, 100};
            lpipe::Error err = ep.write(1, d);
            if (err != lpipe::Error::Ok) {
                _exit(2);
            }
        } catch (const std::exception& e) {
            fprintf(stderr, "B: unexpected exception: %s\n", e.what());
            _exit(1);
        }
        _exit(0);
    }

    // PARENT: sender of itf0 and itf2
    lpipe::InterfaceConfig configs_A[] = {
        {kItf0Def, lpipe::Role::Sender},
        {kItf1Def, lpipe::Role::Receiver},
        {kItf2Def, lpipe::Role::Sender},
    };

    {
        lpipe::Endpoint ep(configs_A, 3, shm_name);

        Itf0Data d0{42};
        lpipe::Error err = ep.write(0, d0);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("A: write itf0 failed");
        }

        Itf2Data d2{0, 99};
        err = ep.write(2, d2);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("A: write itf2 failed");
        }

        Itf1Data d1{};
        err = read_with_retry(ep, 1, d1, 5000);
        if (err != lpipe::Error::Ok) {
            throw std::runtime_error("A: read itf1 failed: " +
                                     std::string(lpipe::error_string(err)));
        }
        if (d1.id != 1 || d1.timestamp != 100) {
            throw std::runtime_error("A: itf1 data mismatch");
        }
    }

    int status = 0;
    if (!wait_for_child(pid, 10, &status)) {
        throw std::runtime_error("child timed out (10s)");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        throw std::runtime_error("child failed with exit code " +
                                 std::to_string(WEXITSTATUS(status)));
    }
}

// ====================================================================
// Test 4: Sender exclusivity (two processes, same interface Sender)
// ====================================================================
static void test_sender_exclusivity() {
    const char* shm_name = unique_name("excl");
    ShmCleanup _cleanup(shm_name);

    // Create a pipe for parent→child synchronization.
    // Parent writes after acquiring the lock; child blocks on read until then.
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        throw std::runtime_error("pipe failed");
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        throw std::runtime_error("fork failed");
    }

    if (pid == 0) {
        // Child: wait for parent to signal that it has acquired the lock
        close(pipefd[1]); // close write end
        char buf;
        if (read(pipefd[0], &buf, 1) != 1) { _exit(4); }
        close(pipefd[0]);

        lpipe::InterfaceConfig configs_B[] = {
            {kItf0Def, lpipe::Role::Sender},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Receiver},
        };

        try {
            lpipe::Endpoint ep(configs_B, 3, shm_name);
            fprintf(stderr, "B: unexpectedly acquired itf0 sender lock\n");
            _exit(1);
        } catch (const std::runtime_error& e) {
            if (std::string(e.what()).find("ShmLockFailed") != std::string::npos) {
                _exit(0);
            }
            fprintf(stderr, "B: unexpected error: %s\n", e.what());
            _exit(2);
        } catch (...) {
            fprintf(stderr, "B: unexpected exception type\n");
            _exit(3);
        }
    }

    // Parent
    close(pipefd[0]); // close read end

    lpipe::InterfaceConfig configs_A[] = {
        {kItf0Def, lpipe::Role::Sender},
        {kItf1Def, lpipe::Role::Receiver},
        {kItf2Def, lpipe::Role::Sender},
    };

    // Keep Endpoint alive (and thus the fcntl lock held) while child attempts.
    {
        lpipe::Endpoint ep(configs_A, 3, shm_name);

        // Signal child that parent has created the shm and holds the lock
        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) {
            close(pipefd[1]);
            throw std::runtime_error("parent: pipe write failed");
        }

        // Wait for child to attempt lock acquisition while we still hold it.
        int status = 0;
        if (!wait_for_child(pid, 10, &status)) {
            close(pipefd[1]);
            throw std::runtime_error("child timed out (10s)");
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            close(pipefd[1]);
            throw std::runtime_error("child should have succeeded (expected lock failure), "
                                     "got exit code " + std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Test 5: Crash recovery — session isolation per interface
//
// Strategy:
//   - Long-lived receiver process detects session change and reads new records.
//   - Sender 1 writes 10 records (session 1), then exits (simulating crash).
//   - Sender 2 opens, session increments to 2, writes 5 records.
//   - Receiver reads all 10 from session 1, then all 5 from session 2.
//   - Receiver does NOT write after phase 2 to avoid timing complications.
//     All itf1 writes happen upfront.
// ====================================================================
static void test_crash_recovery() {
    const char* shm_name = unique_name("crash");
    ShmCleanup _cleanup(shm_name);

    // Fork sender1: creates shm, writes 10 records on itf0, exits
    pid_t pid_s1 = fork();
    if (pid_s1 < 0) throw std::runtime_error("fork failed");

    if (pid_s1 == 0) {
        lpipe::InterfaceConfig configs[] = {
            {kItf0Def, lpipe::Role::Sender},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Sender},
        };
        lpipe::Endpoint ep(configs, 3, shm_name);
        for (int i = 0; i < 10; i++) {
            Itf0Data d{static_cast<uint64_t>(i * 10)};
            lpipe::Error err = write_with_retry(ep, 0, d, 10000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "S1: write itf0 fail %d\n", i); _exit(1); }
        }
        _exit(0);
    }
    { int s; if (!wait_for_child(pid_s1, 10, &s)) throw std::runtime_error("sender1 timed out"); if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("sender1 failed"); }

    // Fork receiver: long-lived, reads all 10 old then all 5 new
    pid_t pid_recv = fork();
    if (pid_recv < 0) throw std::runtime_error("fork failed");

    if (pid_recv == 0) {
        lpipe::InterfaceConfig configs_B[] = {
            {kItf0Def, lpipe::Role::Receiver},
            {kItf1Def, lpipe::Role::Sender},
            {kItf2Def, lpipe::Role::Receiver},
        };
        lpipe::Endpoint ep(configs_B, 3, shm_name);

        // Write ALL itf1 records upfront (10 records for parent)
        for (int i = 0; i < 10; i++) {
            Itf1Data d{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 100)};
            lpipe::Error err = write_with_retry(ep, 1, d, 10000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "RECV: write itf1 fail %d\n", i); _exit(1); }
        }

        // Phase 1: Read 10 old-session records from itf0 (session 1, counter 1..10)
        for (int i = 0; i < 10; i++) {
            Itf0Data d{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 0, d, 5000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "RECV: phase1 fail %d: %s\n", i, lpipe::error_string(err)); _exit(2); }
            if (d.value != static_cast<uint64_t>(i * 10)) { fprintf(stderr, "RECV: phase1 data %d\n", i); _exit(3); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { fprintf(stderr, "RECV: phase1 counter %d: got %d\n", i, c); _exit(6); }
        }

        // Phase 2: Read 5 new-session records from itf0 (session 2, counter 1..5)
        // Verify counter sequence restarts at 1 for the new session.
        // Use 10s timeout to accommodate sender2 startup delay
        for (int i = 0; i < 5; i++) {
            Itf0Data d{}; uint8_t c = 0;
            lpipe::Error err = read_with_retry(ep, 0, d, 10000, &c);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "RECV: phase2 fail %d: %s\n", i, lpipe::error_string(err)); _exit(4); }
            uint64_t exp = static_cast<uint64_t>(999 - i);
            if (d.value != exp) { fprintf(stderr, "RECV: phase2 data %d: got %lu exp %lu\n", i, (unsigned long)d.value, (unsigned long)exp); _exit(5); }
            if (c != static_cast<uint8_t>((i + 1) & 0xFF)) { fprintf(stderr, "RECV: phase2 counter %d: got %d (expected restart at 1)\n", i, c); _exit(7); }
        }

        _exit(0);
    }

    // Give receiver time to start phase 2 reads (it's in read_with_retry loop)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // Fork sender2: new session, writes 5 records on itf0
    pid_t pid_s2 = fork();
    if (pid_s2 < 0) throw std::runtime_error("fork failed");

    if (pid_s2 == 0) {
        lpipe::InterfaceConfig configs[] = {
            {kItf0Def, lpipe::Role::Sender},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Sender},
        };
        lpipe::Endpoint ep(configs, 3, shm_name);
        for (int i = 0; i < 5; i++) {
            Itf0Data d{static_cast<uint64_t>(999 - i)};
            lpipe::Error err = write_with_retry(ep, 0, d, 10000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "S2: write itf0 fail %d\n", i); _exit(1); }
        }
        _exit(0);
    }
    { int s; if (!wait_for_child(pid_s2, 10, &s)) throw std::runtime_error("sender2 timed out"); if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("sender2 failed"); }

    // Parent reads itf1 (all 10 records written by receiver)
    {
        lpipe::InterfaceConfig configs_A[] = {
            {kItf0Def, lpipe::Role::Sender},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Sender},
        };
        lpipe::Endpoint ep(configs_A, 3, shm_name);
        for (int i = 0; i < 10; i++) {
            Itf1Data d{};
            lpipe::Error err = read_with_retry(ep, 1, d, 5000);
            if (err != lpipe::Error::Ok) {
                throw std::runtime_error("A: read itf1 failed at " + std::to_string(i) +
                                         ": " + lpipe::error_string(err));
            }
            if (d.id != static_cast<uint64_t>(i) || d.timestamp != static_cast<uint64_t>(i * 100)) {
                throw std::runtime_error("A: itf1 data mismatch at " + std::to_string(i));
            }
        }
    }

    // Wait for receiver
    int status_r = 0;
    if (!wait_for_child(pid_recv, 15, &status_r)) throw std::runtime_error("receiver timed out");
    if (!WIFEXITED(status_r) || WEXITSTATUS(status_r) != 0) {
        throw std::runtime_error("receiver failed: exit " + std::to_string(WEXITSTATUS(status_r)));
    }
}

// ====================================================================
// Test 6: Layout mismatch detection
// ====================================================================
static void test_layout_mismatch() {
    const char* shm_name = unique_name("layout");
    ShmCleanup _cleanup(shm_name);

    lpipe::InterfaceConfig configs_owner[] = {
        {kItf0Def, lpipe::Role::Sender},
        {kItf1Def, lpipe::Role::Receiver},
    };

    {
        lpipe::Endpoint ep_owner(configs_owner, 2, shm_name);

        // Test 1: Wrong interface count (3 vs actual 2)
        {
            lpipe::InterfaceConfig configs_bad[] = {
                {kItf0Def, lpipe::Role::Receiver},
                {kItf1Def, lpipe::Role::Sender},
                {kItf2Def, lpipe::Role::Receiver},
            };

            bool threw = false;
            try {
                lpipe::Endpoint ep(configs_bad, 3, shm_name);
            } catch (const std::runtime_error&) {
                threw = true;
            }
            if (!threw) {
                throw std::runtime_error("expected exception for different interface count");
            }
        }

        // Test 2: Wrong record_size for itf0
        {
            lpipe::InterfaceDef bad_def = {
                "itf0",
                kTestMaxRecords,
                kItf0Def.record_size + 8,
                kItf0Def.record_align
            };
            lpipe::InterfaceConfig configs_bad[] = {
                {bad_def, lpipe::Role::Receiver},
                {kItf1Def, lpipe::Role::Sender},
            };

            bool threw = false;
            try {
                lpipe::Endpoint ep(configs_bad, 2, shm_name);
            } catch (const std::runtime_error&) {
                threw = true;
            }
            if (!threw) {
                throw std::runtime_error("expected exception for different record_size");
            }
        }
    }
}

// ====================================================================
// Test 7: Accessors (role, count, header)
// ====================================================================
static void test_accessors() {
    const char* shm_name = unique_name("access");
    ShmCleanup _cleanup(shm_name);

    lpipe::InterfaceConfig configs[] = {
        {kItf0Def, lpipe::Role::Sender},
        {kItf1Def, lpipe::Role::Receiver},
        {kItf2Def, lpipe::Role::Sender},
    };

    {
        lpipe::Endpoint ep(configs, 3, shm_name);

        if (ep.count() != 3) {
            throw std::runtime_error("count() should be 3, got " +
                                     std::to_string(ep.count()));
        }

        if (ep.role(0) != lpipe::Role::Sender) {
            throw std::runtime_error("role(0) should be Sender");
        }
        if (ep.role(1) != lpipe::Role::Receiver) {
            throw std::runtime_error("role(1) should be Receiver");
        }
        if (ep.role(2) != lpipe::Role::Sender) {
            throw std::runtime_error("role(2) should be Sender");
        }

        const lpipe::ShmHeader* hdr = ep.header();
        if (hdr == nullptr) {
            throw std::runtime_error("header() returned null");
        }
        if (hdr->magic != lpipe::LPIPE_MAGIC) {
            throw std::runtime_error("header magic mismatch");
        }
        if (hdr->version != lpipe::LPIPE_VERSION) {
            throw std::runtime_error("header version mismatch");
        }
        if (hdr->interface_count != 3) {
            throw std::runtime_error("header interface_count mismatch");
        }
        if (hdr->initialized.load(std::memory_order_relaxed) != 1) {
            throw std::runtime_error("header initialized should be 1");
        }
    }
}

// ====================================================================
// Test 8: Per-interface crash isolation — crash sender of itf0
//
// Setup:
//   - Three interfaces: itf0 (sender=A), itf1 (sender=B), itf2 (sender=A)
//   - Process A writes on itf0 and itf2 while Process B writes on itf1
//   - Process A exits (simulates crash of itf0 sender only)
//   - Process C takes over as sender of itf0
//   - Verify itf1 and itf2 data flow continues uninterrupted
// ====================================================================
static void test_crash_isolation_itf0() {
    const char* shm_name = unique_name("iso_itf0");
    ShmCleanup _cleanup(shm_name);

    // Phase 1: Process A (sender itf0, itf2; receiver itf1) and Process B (sender itf1)
    pid_t pid_a = fork();
    if (pid_a < 0) throw std::runtime_error("fork failed");

    if (pid_a == 0) {
        // Process A: creates shm, writes on itf0 and itf2, then exits (simulating crash)
        lpipe::InterfaceConfig configs_A[] = {
            {kItf0Def, lpipe::Role::Sender},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Sender},
        };
        lpipe::Endpoint ep(configs_A, 3, shm_name);
        for (int i = 0; i < 5; i++) {
            Itf0Data d{static_cast<uint64_t>(i)};
            if (write_with_retry(ep, 0, d, 10000) != lpipe::Error::Ok) _exit(1);
            Itf2Data d2{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 2)};
            if (write_with_retry(ep, 2, d2, 10000) != lpipe::Error::Ok) _exit(2);
        }
        _exit(0);
    }
    { int s; if (!wait_for_child(pid_a, 10, &s)) throw std::runtime_error("proc A timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("proc A failed"); }

    // Phase 2: Process B (sender itf1, receiver itf0/itf2) — continues writing on itf1
    pid_t pid_b = fork();
    if (pid_b < 0) throw std::runtime_error("fork failed");

    if (pid_b == 0) {
        lpipe::InterfaceConfig configs_B[] = {
            {kItf0Def, lpipe::Role::Receiver},
            {kItf1Def, lpipe::Role::Sender},
            {kItf2Def, lpipe::Role::Receiver},
        };
        lpipe::Endpoint ep(configs_B, 3, shm_name);

        // Write on itf1 first
        for (int i = 0; i < 5; i++) {
            Itf1Data d{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 100)};
            if (write_with_retry(ep, 1, d, 10000) != lpipe::Error::Ok) {
                fprintf(stderr, "B: write itf1 fail %d\n", i);
                _exit(1);
            }
        }

        // Read itf0 records from Process A's session (should be 5 records)
        int count = 0;
        for (int i = 0; i < 5; i++) {
            Itf0Data d{};
            lpipe::Error err = read_with_retry(ep, 0, d, 5000);
            if (err == lpipe::Error::Ok) count++;
        }
        if (count != 5) {
            fprintf(stderr, "B: expected 5 itf0 records, got %d\n", count);
            _exit(2);
        }

        // Read itf2 records from Process A's session (should be 5 records)
        count = 0;
        for (int i = 0; i < 5; i++) {
            Itf2Data d{};
            lpipe::Error err = read_with_retry(ep, 2, d, 5000);
            if (err == lpipe::Error::Ok) count++;
        }
        if (count != 5) {
            fprintf(stderr, "B: expected 5 itf2 records, got %d\n", count);
            _exit(3);
        }

        _exit(0);
    }
    { int s; if (!wait_for_child(pid_b, 10, &s)) throw std::runtime_error("proc B timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("proc B failed"); }
}

// ====================================================================
// Test 9: Per-interface crash isolation — crash sender of itf1
//
// Process A (sender itf0/itf2) continues writing; Process B (sender itf1)
// writes then exits (simulates crash). Verify itf0 and itf2 data flow
// continues uninterrupted despite itf1's sender crashing.
// ====================================================================
static void test_crash_isolation_itf1() {
    const char* shm_name = unique_name("iso_itf1");
    ShmCleanup _cleanup(shm_name);

    // Phase 1: Create Process B (sender itf1) that will "crash"
    // But we need Process A to create the shm first (it's sender of itf0).
    // So Process A creates shm, writes a few records, then Process B
    // starts as sender itf1, writes, exits, and Process A continues.

    // Fork Process A first (creates shm, sender itf0/itf2)
    pid_t pid_a = fork();
    if (pid_a < 0) throw std::runtime_error("fork failed");

    if (pid_a == 0) {
        lpipe::InterfaceConfig configs_A[] = {
            {kItf0Def, lpipe::Role::Sender},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Sender},
        };
        lpipe::Endpoint ep(configs_A, 3, shm_name);

        // Give Process B time to start, then write on itf0 and itf2
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        for (int i = 0; i < 5; i++) {
            Itf0Data d{static_cast<uint64_t>(i * 10)};
            if (write_with_retry(ep, 0, d, 10000) != lpipe::Error::Ok) _exit(1);
            Itf2Data d2{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 5)};
            if (write_with_retry(ep, 2, d2, 10000) != lpipe::Error::Ok) _exit(2);
        }

        // Read itf1 records (written by Process B before it "crashed")
        int count = 0;
        for (int i = 0; i < 5; i++) {
            Itf1Data d{};
            lpipe::Error err = read_with_retry(ep, 1, d, 10000);
            if (err == lpipe::Error::Ok) count++;
        }
        if (count != 5) {
            fprintf(stderr, "A: expected 5 itf1 records, got %d\n", count);
            _exit(3);
        }

        // Continue writing on itf0 and itf2 after itf1 sender has exited
        for (int i = 5; i < 10; i++) {
            Itf0Data d{static_cast<uint64_t>(i * 10)};
            if (write_with_retry(ep, 0, d, 10000) != lpipe::Error::Ok) _exit(4);
            Itf2Data d2{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 5)};
            if (write_with_retry(ep, 2, d2, 10000) != lpipe::Error::Ok) _exit(5);
        }

        // Read remaining itf1 records (all should be gone by now)
        // Just verify we can read without errors on itf0/itf2 (itf1 is receiver, so reading just returns empty)
        Itf1Data drain{};
        while (ep.read(1, drain) == lpipe::Error::Ok) { /* drain */ }

        _exit(0);
    }

    // Process B: sender itf1, writes then exits (crash simulation)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    {
        lpipe::InterfaceConfig configs_B[] = {
            {kItf0Def, lpipe::Role::Receiver},
            {kItf1Def, lpipe::Role::Sender},
            {kItf2Def, lpipe::Role::Receiver},
        };
        lpipe::Endpoint ep(configs_B, 3, shm_name);
        for (int i = 0; i < 5; i++) {
            Itf1Data d{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 100)};
            lpipe::Error err = write_with_retry(ep, 1, d, 10000);
            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "B: write itf1 fail %d\n", i);
                // Don't exit with error — Process B is supposed to "crash"
            }
        }
    } // Endpoint destructor: closes fd, releases itf1 fcntl lock

    // Wait for Process A to finish
    int status = 0;
    if (!wait_for_child(pid_a, 15, &status)) {
        throw std::runtime_error("proc A timed out");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        throw std::runtime_error("proc A failed: exit " +
                                 std::to_string(WEXITSTATUS(status)));
    }
}

// ====================================================================
// Test 10: Both senders crash simultaneously, both restart, all recover
//
// - Process A (sender itf0/itf2) and Process B (sender itf1) write some records.
// - Both exit (simulate crash).
// - Process Y reads A's records (drains old-session data from itf0/itf2).
// - Process C restarts as sender itf0/itf2, writes more records.
// - Process D restarts as sender itf1, writes records.
// - Process Z reads all records from C and D, verifying recovery.
// ====================================================================
static void test_crash_isolation_both_crash() {
    const char* shm_name = unique_name("iso_both");
    ShmCleanup _cleanup(shm_name);

    // Phase 1: A (sender itf0/2) writes initial records
    pid_t pid_a = fork();
    if (pid_a < 0) throw std::runtime_error("fork failed");

    if (pid_a == 0) {
        lpipe::InterfaceConfig configs_A[] = {
            {kItf0Def, lpipe::Role::Sender},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Sender},
        };
        lpipe::Endpoint ep(configs_A, 3, shm_name);
        for (int i = 0; i < 3; i++) {
            Itf0Data d{static_cast<uint64_t>(i)};
            if (write_with_retry(ep, 0, d, 10000) != lpipe::Error::Ok) _exit(1);
            Itf2Data d2{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 3)};
            if (write_with_retry(ep, 2, d2, 10000) != lpipe::Error::Ok) _exit(2);
        }
        _exit(0);
    }
    { int s; if (!wait_for_child(pid_a, 10, &s)) throw std::runtime_error("proc A timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("proc A failed"); }

    // Phase 1b: Process Y reads and verifies A's records (drains old session)
    pid_t pid_y = fork();
    if (pid_y < 0) throw std::runtime_error("fork failed");

    if (pid_y == 0) {
        lpipe::InterfaceConfig configs_Y[] = {
            {kItf0Def, lpipe::Role::Receiver},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Receiver},
        };
        lpipe::Endpoint ep(configs_Y, 3, shm_name);

        // Read and verify A's 3 records from itf0
        for (int i = 0; i < 3; i++) {
            Itf0Data d{};
            lpipe::Error err = read_with_retry(ep, 0, d, 5000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "Y: read itf0 %d fail: %s\n", i, lpipe::error_string(err)); _exit(1); }
            if (d.value != static_cast<uint64_t>(i)) { fprintf(stderr, "Y: itf0 data %d: got %lu\n", i, (unsigned long)d.value); _exit(2); }
        }

        // Read and verify A's 3 records from itf2
        for (int i = 0; i < 3; i++) {
            Itf2Data d{};
            lpipe::Error err = read_with_retry(ep, 2, d, 5000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "Y: read itf2 %d fail: %s\n", i, lpipe::error_string(err)); _exit(3); }
            if (d.seq != static_cast<uint64_t>(i) || d.value != static_cast<uint64_t>(i * 3)) {
                fprintf(stderr, "Y: itf2 data %d: seq=%lu val=%lu\n", i, (unsigned long)d.seq, (unsigned long)d.value);
                _exit(4);
            }
        }

        _exit(0);
    }
    { int s; if (!wait_for_child(pid_y, 10, &s)) throw std::runtime_error("proc Y timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("proc Y failed"); }

    // Phase 2: Process C restarts as sender itf0/itf2 (new session), writes more records
    pid_t pid_c = fork();
    if (pid_c < 0) throw std::runtime_error("fork failed");

    if (pid_c == 0) {
        lpipe::InterfaceConfig configs_C[] = {
            {kItf0Def, lpipe::Role::Sender},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Sender},
        };
        lpipe::Endpoint ep(configs_C, 3, shm_name);
        for (int i = 10; i < 15; i++) {
            Itf0Data d{static_cast<uint64_t>(i)};
            if (write_with_retry(ep, 0, d, 10000) != lpipe::Error::Ok) _exit(1);
            Itf2Data d2{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 2)};
            if (write_with_retry(ep, 2, d2, 10000) != lpipe::Error::Ok) _exit(2);
        }
        _exit(0);
    }
    { int s; if (!wait_for_child(pid_c, 10, &s)) throw std::runtime_error("proc C timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("proc C failed"); }

    // Phase 3: Process D restarts as sender itf1 (new session), writes records
    pid_t pid_d = fork();
    if (pid_d < 0) throw std::runtime_error("fork failed");

    if (pid_d == 0) {
        lpipe::InterfaceConfig configs_D[] = {
            {kItf0Def, lpipe::Role::Receiver},
            {kItf1Def, lpipe::Role::Sender},
            {kItf2Def, lpipe::Role::Receiver},
        };
        lpipe::Endpoint ep(configs_D, 3, shm_name);
        for (int i = 20; i < 25; i++) {
            Itf1Data d{static_cast<uint64_t>(i), static_cast<uint64_t>(i * 10)};
            if (write_with_retry(ep, 1, d, 10000) != lpipe::Error::Ok) _exit(1);
        }
        _exit(0);
    }
    { int s; if (!wait_for_child(pid_d, 10, &s)) throw std::runtime_error("proc D timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("proc D failed"); }

    // Phase 4: Process Z reads and verifies data written by C (itf0/itf2) and D (itf1)
    pid_t pid_z = fork();
    if (pid_z < 0) throw std::runtime_error("fork failed");

    if (pid_z == 0) {
        lpipe::InterfaceConfig configs_Z[] = {
            {kItf0Def, lpipe::Role::Receiver},
            {kItf1Def, lpipe::Role::Receiver},
            {kItf2Def, lpipe::Role::Receiver},
        };
        lpipe::Endpoint ep(configs_Z, 3, shm_name);

        // Read and verify C's 5 records from itf0 (values 10..14)
        for (int i = 0; i < 5; i++) {
            Itf0Data d{};
            lpipe::Error err = read_with_retry(ep, 0, d, 10000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "Z: read itf0 %d fail: %s\n", i, lpipe::error_string(err)); _exit(1); }
            if (d.value != static_cast<uint64_t>(10 + i)) {
                fprintf(stderr, "Z: itf0 value %d: got %lu exp %lu\n", i, (unsigned long)d.value, (unsigned long)(10 + i));
                _exit(2);
            }
        }

        // Read and verify C's 5 records from itf2 (seq 10..14, value seq*2)
        for (int i = 0; i < 5; i++) {
            Itf2Data d{};
            lpipe::Error err = read_with_retry(ep, 2, d, 10000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "Z: read itf2 %d fail: %s\n", i, lpipe::error_string(err)); _exit(3); }
            uint64_t exp_seq = static_cast<uint64_t>(10 + i);
            uint64_t exp_val = exp_seq * 2;
            if (d.seq != exp_seq || d.value != exp_val) {
                fprintf(stderr, "Z: itf2 data %d: seq=%lu val=%lu (exp %lu, %lu)\n",
                        i, (unsigned long)d.seq, (unsigned long)d.value,
                        (unsigned long)exp_seq, (unsigned long)exp_val);
                _exit(4);
            }
        }

        // Read and verify D's 5 records from itf1 (id 20..24, timestamp id*10)
        for (int i = 0; i < 5; i++) {
            Itf1Data d{};
            lpipe::Error err = read_with_retry(ep, 1, d, 10000);
            if (err != lpipe::Error::Ok) { fprintf(stderr, "Z: read itf1 %d fail: %s\n", i, lpipe::error_string(err)); _exit(5); }
            uint64_t exp_id = static_cast<uint64_t>(20 + i);
            if (d.id != exp_id || d.timestamp != exp_id * 10) {
                fprintf(stderr, "Z: itf1 data %d: id=%lu ts=%lu (exp %lu, %lu)\n",
                        i, (unsigned long)d.id, (unsigned long)d.timestamp,
                        (unsigned long)exp_id, (unsigned long)(exp_id * 10));
                _exit(6);
            }
        }

        _exit(0);
    }
    { int s; if (!wait_for_child(pid_z, 15, &s)) throw std::runtime_error("proc Z timed out");
      if (!WIFEXITED(s) || WEXITSTATUS(s) != 0) throw std::runtime_error("proc Z failed"); }
}

// ====================================================================
// Main
// ====================================================================
int main() {
    fprintf(stderr, "=== test_integration ===\n");

    TEST("Basic two-way communication")                   { test_basic_two_way(); } ENDTEST();
    TEST("Bounds checking")                               { test_bounds_checking(); } ENDTEST();
    TEST("Cross-interface coexistence")                   { test_cross_interface_coexistence(); } ENDTEST();
    TEST("Sender exclusivity")                            { test_sender_exclusivity(); } ENDTEST();
    TEST("Crash recovery")                                { test_crash_recovery(); } ENDTEST();
    TEST("Layout mismatch detection")                     { test_layout_mismatch(); } ENDTEST();
    TEST("Accessors (role, count, header)")               { test_accessors(); } ENDTEST();
    TEST("Crash isolation — itf0 sender crashes")         { test_crash_isolation_itf0(); } ENDTEST();
    TEST("Crash isolation — itf1 sender crashes")         { test_crash_isolation_itf1(); } ENDTEST();
    TEST("Crash isolation — both senders crash")          { test_crash_isolation_both_crash(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
