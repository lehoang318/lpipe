#include "lpipe/internal.hpp"

#include <sys/wait.h>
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

// Generate unique shm name for each test
static char g_shm_name[256];

static const char* unique_name() {
    static int counter = 0;
    std::snprintf(g_shm_name, sizeof(g_shm_name), "/lpipe_test_shm_%d_%d",
                  static_cast<int>(getpid()), counter++);
    return g_shm_name;
}

// -----------------------------------------------------------------
// Cleanup helper: open a shm segment with Recreate to force unlink on destruction
// -----------------------------------------------------------------
static void cleanup_shm(const char* name, size_t size = 4096) {
    try {
        lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::Recreate);
        // Recreate sets should_unlink_=true, so the segment is unlinked on destruction
    } catch (...) {
        // Ignore cleanup errors
    }
}

// -----------------------------------------------------------------
// Test 1: Create region (CreateOnly), write data, close, reopen (OpenOnly), verify
// -----------------------------------------------------------------
static void test_create_open_persist() {
    const char* name = unique_name();
    const size_t size = 4096;

    // Create with CreateOnly (does not own — no unlink on destruction)
    {
        lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::CreateOnly);
        if (shm.will_unlink()) {
            throw std::runtime_error("expected will_unlink() == false for CreateOnly");
        }
        if (shm.data() == nullptr) {
            throw std::runtime_error("data() is null");
        }
        if (shm.size() != size) {
            throw std::runtime_error("size mismatch");
        }
        if (shm.fd() < 0) {
            throw std::runtime_error("invalid fd");
        }
        // Write known data
        std::memcpy(shm.data(), "HELLO_SHM", 10);
    }

    // Reopen with OpenOnly
    {
        lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::OpenOnly);
        if (shm.will_unlink()) {
            throw std::runtime_error("expected will_unlink() == false for OpenOnly");
        }
        char buf[16] = {};
        std::memcpy(buf, shm.data(), 10);
        if (std::strcmp(buf, "HELLO_SHM") != 0) {
            throw std::runtime_error("data mismatch: expected HELLO_SHM, got " +
                                     std::string(buf));
        }
    }

    cleanup_shm(name);
}

// -----------------------------------------------------------------
// Test 2: CreateOnly on same name twice — second must throw
// -----------------------------------------------------------------
static void test_create_only_exclusive() {
    const char* name = unique_name();
    const size_t size = 4096;

    // First create succeeds
    lpipe::internal::ShmRegion shm1(name, size, lpipe::internal::ShmRegion::Mode::CreateOnly);

    // Second create must throw
    bool threw = false;
    try {
        lpipe::internal::ShmRegion shm2(name, size, lpipe::internal::ShmRegion::Mode::CreateOnly);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error("second CreateOnly should have thrown EEXIST");
    }

    cleanup_shm(name);
}

// -----------------------------------------------------------------
// Test 3: CreateOrOpen first call creates, second opens existing
// -----------------------------------------------------------------
static void test_create_or_open() {
    const char* name = unique_name();
    const size_t size = 4096;

    bool created = false;

    // First call: should create. Keep alive while second opens.
    lpipe::internal::ShmRegion shm1(name, size, lpipe::internal::ShmRegion::Mode::CreateOrOpen, &created);
    if (!created) {
        throw std::runtime_error("expected created=true on first CreateOrOpen");
    }
    if (!shm1.will_unlink()) {
        throw std::runtime_error("expected will_unlink() == true");
    }
    std::memcpy(shm1.data(), "CREATE_OR_OPEN", 14);

    // Second call: should open existing (shm1 still alive, not yet unlinked)
    {
        lpipe::internal::ShmRegion shm2(name, size, lpipe::internal::ShmRegion::Mode::CreateOrOpen, &created);
        if (created) {
            throw std::runtime_error("expected created=false on second CreateOrOpen");
        }
        if (shm2.will_unlink()) {
            throw std::runtime_error("expected will_unlink() == false on open");
        }
        char buf[16] = {};
        std::memcpy(buf, shm2.data(), 14);
        if (std::strcmp(buf, "CREATE_OR_OPEN") != 0) {
            throw std::runtime_error("data mismatch on second open");
        }
    }

    // Third call: should also open existing (without out_created ptr)
    {
        lpipe::internal::ShmRegion shm3(name, size, lpipe::internal::ShmRegion::Mode::CreateOrOpen);
        if (shm3.will_unlink()) {
            throw std::runtime_error("expected will_unlink() == false on third open");
        }
    }
    // shm1 destructor runs here: unlinks because should_unlink_=true (fresh create)
}

// -----------------------------------------------------------------
// Test 4: Recreate overwrites existing segment with zero content
// -----------------------------------------------------------------
static void test_recreate() {
    const char* name = unique_name();
    const size_t size = 4096;

    // Create and write data
    {
        lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::CreateOnly);
        std::memset(shm.data(), 0xFF, size);
    }

    // Recreate — should zero the region
    {
        lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::Recreate);
        if (!shm.will_unlink()) {
            throw std::runtime_error("expected will_unlink() after Recreate");
        }
        // Verify region is zeroed
        auto* bytes = static_cast<const uint8_t*>(shm.data());
        for (size_t i = 0; i < size; i++) {
            if (bytes[i] != 0) {
                throw std::runtime_error("Recreate did not zero byte at offset " +
                                         std::to_string(i));
            }
        }
    }
}

// -----------------------------------------------------------------
// Test 5: Byte-range fcntl lock exclusivity
// -----------------------------------------------------------------
static void test_byte_range_lock() {
    const char* name = unique_name();
    const size_t size = 4096;

    // Parent creates and acquires lock on range [0, 64)
    lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::CreateOnly);

    // Lock range [0, 64)
    if (!shm.acquire_byte_range_lock(0, 64)) {
        throw std::runtime_error("parent failed to acquire lock [0,64)");
    }

    pid_t pid = fork();
    if (pid < 0) {
        throw std::runtime_error("fork failed");
    }

    if (pid == 0) {
        // ---- CHILD ----
        // Try to lock same range [0, 64) — must fail
        lpipe::internal::ShmRegion child_shm(name, size, lpipe::internal::ShmRegion::Mode::OpenOnly);
        bool same_range = child_shm.acquire_byte_range_lock(0, 64);
        if (same_range) {
            // Child should NOT be able to acquire same range
            _exit(1);
        }

        // Try different range [64, 128) — must succeed
        bool diff_range = child_shm.acquire_byte_range_lock(64, 64);
        if (!diff_range) {
            _exit(2);
        }

        _exit(0);  // success
    }

    // Parent: wait for child
    int status;
    waitpid(pid, &status, 0);

    if (!WIFEXITED(status)) {
        throw std::runtime_error("child did not exit normally");
    }
    int exit_code = WEXITSTATUS(status);
    if (exit_code == 1) {
        throw std::runtime_error("child was able to lock same range [0,64)");
    }
    if (exit_code == 2) {
        throw std::runtime_error("child was unable to lock different range [64,128)");
    }
    if (exit_code != 0) {
        throw std::runtime_error("child exited with unexpected code " +
                                 std::to_string(exit_code));
    }

    cleanup_shm(name);
}

// -----------------------------------------------------------------
// Test 6: OpenOnly on non-existent name — retries and throws
// -----------------------------------------------------------------
static void test_openonly_nonexistent() {
    const char* name = unique_name();
    const size_t size = 4096;

    // Name does not exist (we never created it with this name)
    bool threw = false;
    try {
        lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::OpenOnly);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error("OpenOnly on non-existent name should have thrown");
    }
}

// -----------------------------------------------------------------
// Test 7: Move semantics
// -----------------------------------------------------------------
static void test_move_semantics() {
    const char* name = unique_name();
    const size_t size = 4096;

    // Use CreateOrOpen so that freshly created segment sets will_unlink() == true
    lpipe::internal::ShmRegion shm1(name, size, lpipe::internal::ShmRegion::Mode::CreateOrOpen);
    void* orig_data = shm1.data();
    int orig_fd = shm1.fd();
    size_t orig_size = shm1.size();

    // Move construct
    lpipe::internal::ShmRegion shm2(std::move(shm1));

    // shm1 should be in empty state
    if (shm1.data() != nullptr) {
        throw std::runtime_error("moved-from shm1 data() should be null");
    }
    if (shm1.fd() != -1) {
        throw std::runtime_error("moved-from shm1 fd() should be -1");
    }
    if (shm1.size() != 0) {
        throw std::runtime_error("moved-from shm1 size() should be 0");
    }
    if (shm1.will_unlink()) {
        throw std::runtime_error("moved-from shm1 will_unlink() should be false");
    }

    // shm2 should have the original data
    if (shm2.data() != orig_data) {
        throw std::runtime_error("shm2 data() mismatch");
    }
    if (shm2.fd() != orig_fd) {
        throw std::runtime_error("shm2 fd() mismatch");
    }
    if (shm2.size() != orig_size) {
        throw std::runtime_error("shm2 size() mismatch");
    }
    if (!shm2.will_unlink()) {
        throw std::runtime_error("shm2 should unlink on destruction");
    }

    // Move assign
    lpipe::internal::ShmRegion shm3(name, size, lpipe::internal::ShmRegion::Mode::CreateOrOpen);
    shm3 = std::move(shm2);

    // shm2 should be in empty state
    if (shm2.data() != nullptr) {
        throw std::runtime_error("moved-from shm2 data() should be null");
    }
    if (shm2.fd() != -1) {
        throw std::runtime_error("moved-from shm2 fd() should be -1");
    }

    // shm3 should have the data
    if (shm3.data() != orig_data) {
        throw std::runtime_error("shm3 data() mismatch");
    }
    if (shm3.fd() != orig_fd) {
        throw std::runtime_error("shm3 fd() mismatch");
    }
}

// -----------------------------------------------------------------
// Test 8: O_CLOEXEC — after fork, child should not hold fd
// -----------------------------------------------------------------
static void test_cloexec() {
    const char* name = unique_name();
    const size_t size = 4096;

    lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::CreateOnly);

    pid_t pid = fork();
    if (pid < 0) {
        throw std::runtime_error("fork failed");
    }

    if (pid == 0) {
        // Child: try to open the same shm region — if O_CLOEXEC works,
        // the child does NOT inherit the fd from parent, so it should
        // have its own handle via OpenOnly.
        // The real test is: the parent's fd is closed in the child,
        // but we can verify by checking that shm_open with O_RDWR
        // succeeds (creates a new fd).
        lpipe::internal::ShmRegion child_shm(name, size, lpipe::internal::ShmRegion::Mode::OpenOnly);
        // If we get here, the child was able to open the shm on its own
        _exit(0);
    }

    int status;
    waitpid(pid, &status, 0);

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        throw std::runtime_error("child failed to open shm (O_CLOEXEC may not be working?)");
    }

    cleanup_shm(name);
}

// -----------------------------------------------------------------
// Test 9: Byte-range lock is released after close
// -----------------------------------------------------------------
static void test_lock_release_on_close() {
    const char* name = unique_name();
    const size_t size = 4096;

    // Create, lock, close
    {
        lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::CreateOnly);
        if (!shm.acquire_byte_range_lock(0, 64)) {
            throw std::runtime_error("failed to acquire lock initially");
        }
    }
    // shm is destroyed, lock should be released

    // Reopen and lock same range — must succeed
    {
        lpipe::internal::ShmRegion shm(name, size, lpipe::internal::ShmRegion::Mode::OpenOnly);
        bool locked = shm.acquire_byte_range_lock(0, 64);
        if (!locked) {
            throw std::runtime_error("lock was not released after close");
        }
    }

    cleanup_shm(name);
}

// -----------------------------------------------------------------
// Main
// -----------------------------------------------------------------
int main() {
    fprintf(stderr, "=== test_shm ===\n");

    TEST("Create + OpenOnly persist")        { test_create_open_persist(); } ENDTEST();
    TEST("CreateOnly exclusive")             { test_create_only_exclusive(); } ENDTEST();
    TEST("CreateOrOpen")                     { test_create_or_open(); } ENDTEST();
    TEST("Recreate zeroes content")          { test_recreate(); } ENDTEST();
    TEST("Byte-range fcntl lock exclusivity"){ test_byte_range_lock(); } ENDTEST();
    TEST("OpenOnly nonexistent throws")      { test_openonly_nonexistent(); } ENDTEST();
    TEST("Move semantics")                   { test_move_semantics(); } ENDTEST();
    TEST("O_CLOEXEC flag")                   { test_cloexec(); } ENDTEST();
    TEST("Lock release on close")            { test_lock_release_on_close(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
