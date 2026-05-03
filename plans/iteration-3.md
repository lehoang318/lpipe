# Iteration 3: Integration Testing, Benchmarks, and Documentation

## Objective
Validate the complete end-to-end workflow with multi-process integration tests, measure performance, and produce user-facing documentation.

## Deliverables (Files to Create/Modify)

```
tests/integration_test.cpp              (new)
tests/benchmark.cpp                     (new)
README.md                               (new)
docs/architecture.md                    (new)
docs/api.md                             (new)
CMakeLists.txt                          (modify)
```

## Dependencies
- **Iteration 2 must be complete.** Integration tests and benchmarks compile against generated headers and link `lpipe_core`.

## Detailed Tasks

### Task 3.1: Integration Test (`tests/integration_test.cpp`)

Create `tests/integration_test.cpp` that uses `fork()` to run sender and receiver in separate processes communicating through real shared memory.

**Requirements:**
- Uses `examples/config.json` (via generated headers).
- Tests both interfaces (`vehicle_state` and `diagnostics`) simultaneously.
- Parent process = sender. Child process = receiver.
- Sender writes `kNumMessages` (100,000) to each interface.
- Receiver reads until it has received `kNumMessages` from each interface.
- A POSIX pipe is used to communicate the test result from child to parent.

**Test logic:**

```cpp
#include "test_common.hpp"
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"
#include <unistd.h>
#include <sys/wait.h>
#include <cstring>

using namespace lpipe;

constexpr int kNumMessages = 100000;
const char* kShmName = "/lpipe_integration_test";

// NOTE: Both integration sub-tests intentionally use the full multi-interface layout
// (lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces) even though each test exercises
// only a single interface. This is a design decision: the sender always initializes
// the complete layout defined in config.json.

TEST(integration_vehicle_state) {
    SharedMemory::Unlink(kShmName);
    int pipefd[2];
    ASSERT_EQ(pipe(pipefd), 0);
    int handshake[2];
    ASSERT_EQ(pipe(handshake), 0);

    // Initialize sender BEFORE fork so child inherits the mapping
    LpipeContext ctx;
    ASSERT_TRUE(ctx.InitializeSender(kShmName, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces));

    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        // Child = receiver
        close(pipefd[0]);
        close(handshake[1]);
        // Wait for parent to signal that initialization is complete
        uint8_t ready = 0;
        ssize_t n = read(handshake[0], &ready, 1);
        if (n != 1 || ready != 1) {
            uint8_t result = 1;
            write(pipefd[1], &result, 1);
            close(pipefd[1]);
            close(handshake[0]);
            _exit(1);
        }
        close(handshake[0]);
        auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
        int received = 0;
        uint8_t last_counter = 255;
        bool failed = false;
        while (received < kNumMessages) {
            lpipe_gen::VehicleState state;
            uint8_t counter = 0;
            auto e = buf.Read(state, &counter, nullptr);
            if (e == Error::Ok) {
                uint8_t expected = (last_counter + 1) & 0xFF;
                if (counter != expected) {
                    failed = true;
                    break;
                }
                if (state.speed_mps != static_cast<float>(received) * 0.5f) {
                    failed = true;
                    break;
                }
                last_counter = counter;
                ++received;
            } else {
                failed = true;
                break;
            }
        }
        uint8_t result = failed ? 2 : 0;
        write(pipefd[1], &result, 1);
        close(pipefd[1]);
        _exit(0);
    } else {
        // Parent = sender
        close(pipefd[1]);
        close(handshake[0]);
        // Signal child that sender initialization is complete
        uint8_t ready = 1;
        write(handshake[1], &ready, 1);
        close(handshake[1]);

        auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
        for (int i = 0; i < kNumMessages; ++i) {
            lpipe_gen::VehicleState state{};
            state.speed_mps = static_cast<float>(i) * 0.5f;
            state.gear = static_cast<uint8_t>((i % 6) + 1);
            state.rpm = 1000 + static_cast<uint32_t>(i * 10);
            state.flags = 0x01;
            auto e = buf.Write(state);
            ASSERT_EQ(e, Error::Ok);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        uint8_t child_result = 255;
        ssize_t n = read(pipefd[0], &child_result, 1);
        ASSERT_EQ(n, 1);
        ASSERT_EQ(child_result, 0u);
        close(pipefd[0]);
        SharedMemory::Unlink(kShmName);
    }
}

TEST(integration_diagnostics) {
    SharedMemory::Unlink(kShmName);
    int pipefd[2];
    ASSERT_EQ(pipe(pipefd), 0);
    int handshake[2];
    ASSERT_EQ(pipe(handshake), 0);

    // Initialize sender BEFORE fork so child inherits the mapping
    LpipeContext ctx;
    ASSERT_TRUE(ctx.InitializeSender(kShmName, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces));

    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        close(handshake[1]);
        // Wait for parent to signal that initialization is complete
        uint8_t ready = 0;
        ssize_t n = read(handshake[0], &ready, 1);
        if (n != 1 || ready != 1) {
            uint8_t result = 1;
            write(pipefd[1], &result, 1);
            close(pipefd[1]);
            close(handshake[0]);
            _exit(1);
        }
        close(handshake[0]);
        auto buf = ctx.OpenTypedBuffer<lpipe_gen::Diagnostics>("diagnostics");
        int received = 0;
        uint8_t last_counter = 255;
        bool failed = false;
        while (received < kNumMessages) {
            lpipe_gen::Diagnostics diag;
            uint8_t counter = 0;
            auto e = buf.Read(diag, &counter, nullptr);
            if (e == Error::Ok) {
                uint8_t expected = (last_counter + 1) & 0xFF;
                if (counter != expected) {
                    failed = true;
                    break;
                }
                if (diag.error_code != -received) {
                    failed = true;
                    break;
                }
                if (diag.payload[0] != static_cast<uint8_t>(received & 0xFF)) {
                    failed = true;
                    break;
                }
                last_counter = counter;
                ++received;
            } else {
                failed = true;
                break;
            }
        }
        uint8_t result = failed ? 2 : 0;
        write(pipefd[1], &result, 1);
        close(pipefd[1]);
        _exit(0);
    } else {
        close(pipefd[1]);
        close(handshake[0]);
        // Signal child that sender initialization is complete
        uint8_t ready = 1;
        write(handshake[1], &ready, 1);
        close(handshake[1]);

        auto buf = ctx.OpenTypedBuffer<lpipe_gen::Diagnostics>("diagnostics");
        for (int i = 0; i < kNumMessages; ++i) {
            lpipe_gen::Diagnostics diag{};
            diag.error_code = -i;
            diag.severity = static_cast<uint8_t>(i % 4);
            for (int j = 0; j < 32; ++j) {
                diag.payload[j] = static_cast<uint8_t>((i + j) & 0xFF);
            }
            auto e = buf.Write(diag);
            ASSERT_EQ(e, Error::Ok);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        uint8_t child_result = 255;
        ssize_t n = read(pipefd[0], &child_result, 1);
        ASSERT_EQ(n, 1);
        ASSERT_EQ(child_result, 0u);
        close(pipefd[0]);
        SharedMemory::Unlink(kShmName);
    }
}

int main() {
    std::cout << "integration_test\n";
    RUN_TEST(integration_vehicle_state);
    RUN_TEST(integration_diagnostics);
    std::cout << "All integration tests passed.\n";
    return 0;
}
```

**Notes:**
- The sender initializes shared memory **before** forking. The child inherits the mapping and only needs to create its own `LpipeContext` and `TypedCircularBuffer` instances (buffer indices and counters are local to each process).
- A pipe-based handshake ensures the child waits for the parent's initialization to complete before attaching and reading.
- The shared memory name is unlinked after each test to prevent pollution between runs.

### Task 3.2: Performance Benchmark (`tests/benchmark.cpp`)

Create `tests/benchmark.cpp` that measures latency and throughput for the `vehicle_state` interface.

**Requirements:**
- Uses `fork()`. Parent = sender, child = receiver.
- Sends `kNumMessages` = 1,000,000 records.
- Latency is measured as `receiver_time_ns - sender_time_ns` for each message. Because both processes use `CLOCK_MONOTONIC`, the delta is meaningful.
- The benchmark tracks min, max, and average latency.
- Throughput is computed as `kNumMessages / elapsed_seconds`.
- The benchmark prints a human-readable report to stdout.
- No assertion on absolute latency (hardware dependent), but the test asserts zero corrupted/missed records.

**Implementation sketch:**

```cpp
#include <iostream>
#include <iomanip>
#include <vector>
#include <algorithm>
#include <numeric>
#include <unistd.h>
#include <sys/wait.h>
#include "lpipe/lpipe.hpp"
#include "lpipe/sync.hpp"
#include "lpipe_gen_all.hpp"

using namespace lpipe;

constexpr int kNumMessages = 1000000;
const char* kShmName = "/lpipe_benchmark";

int main() {
    SharedMemory::Unlink(kShmName);
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        std::cerr << "pipe failed\n";
        return 1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        std::cerr << "fork failed\n";
        return 1;
    }
    if (pid == 0) {
        // Child = receiver
        close(pipefd[1]);
        LpipeContext ctx;
        if (!ctx.InitializeReceiver(kShmName)) {
            _exit(1);
        }
        auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
        std::vector<uint64_t> latencies;
        latencies.reserve(kNumMessages);
        int received = 0;
        uint8_t last_counter = 255;
        bool failed = false;
        while (received < kNumMessages) {
            lpipe_gen::VehicleState state;
            uint8_t counter = 0;
            uint64_t ts = 0;
            auto e = buf.Read(state, &counter, &ts);
            if (e == Error::Ok) {
                uint8_t expected = (last_counter + 1) & 0xFF;
                if (counter != expected) {
                    failed = true;
                    break;
                }
                uint64_t now = sync::NowNs();
                if (now >= ts) {
                    latencies.push_back(now - ts);
                }
                last_counter = counter;
                ++received;
            } else {
                failed = true;
                break;
            }
        }
        uint8_t status = failed ? 1 : 0;
        write(pipefd[1], &status, 1);
        // Write latency count and data
        uint64_t count = latencies.size();
        write(pipefd[1], &count, sizeof(count));
        for (auto l : latencies) {
            write(pipefd[1], &l, sizeof(l));
        }
        close(pipefd[1]);
        _exit(0);
    } else {
        // Parent = sender
        close(pipefd[0]);
        LpipeContext ctx;
        if (!ctx.InitializeSender(kShmName, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces)) {
            std::cerr << "Sender init failed\n";
            return 1;
        }
        auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
        uint64_t start_ns = sync::NowNs();
        for (int i = 0; i < kNumMessages; ++i) {
            lpipe_gen::VehicleState state{};
            state.speed_mps = static_cast<float>(i);
            state.gear = 1;
            state.rpm = 1000;
            state.flags = 0;
            auto e = buf.Write(state);
            if (e != Error::Ok) {
                std::cerr << "Write failed at " << i << "\n";
                return 1;
            }
        }
        uint64_t send_done_ns = sync::NowNs();
        int wstatus = 0;
        waitpid(pid, &wstatus, 0);
        uint8_t child_status = 1;
        if (read(pipefd[0], &child_status, 1) != 1) {
            std::cerr << "Failed to read child status\n";
            return 1;
        }
        uint64_t latency_count = 0;
        if (read(pipefd[0], &latency_count, sizeof(latency_count)) != static_cast<ssize_t>(sizeof(latency_count))) {
            std::cerr << "Failed to read latency count\n";
            return 1;
        }
        std::vector<uint64_t> latencies;
        latencies.resize(latency_count);
        for (uint64_t i = 0; i < latency_count; ++i) {
            if (read(pipefd[0], &latencies[i], sizeof(uint64_t)) != static_cast<ssize_t>(sizeof(uint64_t))) {
                std::cerr << "Failed to read latency sample\n";
                return 1;
            }
        }
        close(pipefd[0]);
        SharedMemory::Unlink(kShmName);
        if (child_status != 0) {
            std::cerr << "Receiver reported failure\n";
            return 1;
        }
        if (latency_count == 0) {
            std::cerr << "No latency samples collected\n";
            return 1;
        }
        uint64_t min_lat = *std::min_element(latencies.begin(), latencies.end());
        uint64_t max_lat = *std::max_element(latencies.begin(), latencies.end());
        uint64_t avg_lat = std::accumulate(latencies.begin(), latencies.end(), 0ULL) / latency_count;
        double elapsed_sec = static_cast<double>(send_done_ns - start_ns) / 1e9;
        double throughput = static_cast<double>(kNumMessages) / elapsed_sec;
        std::cout << "=== lpipe Benchmark Results ===\n";
        std::cout << "Messages: " << kNumMessages << "\n";
        std::cout << "Latency (ns): min=" << min_lat << " avg=" << avg_lat << " max=" << max_lat << "\n";
        std::cout << "Sender throughput: " << std::fixed << std::setprecision(0) << throughput << " msgs/sec\n";
        std::cout << "Zero missed records: YES\n";
        return 0;
    }
}
```

**Important:** The benchmark is a standalone executable, not a `ctest` assertion-based test. It returns 0 on success, non-zero on failure.

### Task 3.3: CMake Updates

Add to `CMakeLists.txt`:

```cmake
add_executable(integration_test tests/integration_test.cpp)
add_dependencies(integration_test lpipe_generate)
target_link_libraries(integration_test PRIVATE lpipe_core Threads::Threads)
add_test(NAME integration_test COMMAND integration_test)

add_executable(benchmark tests/benchmark.cpp)
add_dependencies(benchmark lpipe_generate)
target_link_libraries(benchmark PRIVATE lpipe_core Threads::Threads)
# benchmark is NOT added as a ctest test by default; run manually with ./benchmark
```

Also add Release build type flags:

```cmake
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
```

### Task 3.4: Documentation

#### `README.md`

Create `README.md` with the following sections:

1. **Overview**: One-paragraph description of lpipe (local IPC over POSIX shared memory, zero external dependencies, JSON-configured interfaces).
2. **Prerequisites**: GCC, CMake 3.25+, Python 3.10+.
3. **Quick Start**:
   ```bash
   git clone <repo>
   cd lpipe
   mkdir build && cd build
   cmake ..
   make -j
   ctest --output-on-failure
   ```
4. **Defining an Interface**:
   - Show a minimal `config.json` example.
   - Document supported types: `uint8`, `uint32`, `int32`, `float32`, `bytes` (with `size`).
   - Document constraints: flat struct only, max_records >= 1, valid C identifiers for names.
5. **Code Generation**:
   ```bash
   python3 scripts/lpipe_gen.py -i examples/config.json -o generated/
   ```
   - Explain generated files: `lpipe_gen_<name>.hpp`, `lpipe_gen_all.hpp`, `lpipe_gen_layout.hpp`.
6. **Using the Library**:
   - Sender example (copy/adapt from `examples/example_sender.cpp`).
   - Receiver example (copy/adapt from `examples/example_receiver.cpp`).
7. **Running the Benchmark**:
   ```bash
   ./benchmark
   ```
8. **Cleaning Up Shared Memory**:
   - Explain that POSIX shared memory persists until `shm_unlink` or reboot.
   - Provide shell command: `ls /dev/shm/` and `rm /dev/shm/lpipe_*` (or use the library's `SharedMemory::Unlink`).
9. **Project Structure**: Brief tree of key directories.

#### `docs/architecture.md`

Create `docs/architecture.md` with:

1. **Shared Memory Layout**: ASCII diagram showing GlobalHeader, metadata array, and per-interface data regions. Explain 64-byte alignment.
2. **Record Format**: Diagram of `RecordHeader` (16 bytes) + user struct. Explain each field.
3. **Synchronization**:
   - Explain the per-slot state machine (empty -> writing -> ready -> empty).
   - Explain sender backpressure: sender waits until slot is empty before writing.
   - Explain receiver polling: receiver checks `ready` flag, validates consecutive counter, then marks empty.
   - Mention memory ordering (`__atomic` builtins).
4. **Circular Buffer Behavior**:
   - Sender writes to `write_index` and advances modulo `max_records`.
   - Receiver reads from `read_index` and advances modulo `max_records`.
   - Counter is 8-bit; wrapping is expected. Non-consecutive values indicate data loss.
5. **Code Generation Pipeline**:
   - JSON -> `validate.py` -> `lpipe_gen.py` -> C++ headers -> compiled into application.
6. **Assumptions / Limitations**:
   - One sender and one receiver per interface.
   - 8-bit counter cannot detect a full 256-record lap.
   - Same machine, same endianness.

#### `docs/api.md`

Create `docs/api.md` with:

1. **`lpipe::SharedMemory`**:
   - `Create(name, size) -> std::optional<SharedMemory>`
   - `Open(name) -> std::optional<SharedMemory>`
   - `static Unlink(name) -> bool`
   - `data() -> void*`, `size() -> size_t`
2. **`lpipe::ShmManager`**:
   - `Initialize(name, defs, num_defs) -> bool`
   - `Attach(name) -> bool`
   - `FindInterface(name) -> InterfaceMetadata*`
3. **`lpipe::CircularBuffer`**:
   - `Init(base_data, max_records, record_size, user_offset) -> bool`
   - `Write(user_data) -> Error`
   - `Read(user_data, out_counter, out_timestamp) -> Error`
   - `TryWrite / TryRead`
4. **`lpipe::TypedCircularBuffer<T>`**:
   - `Init(meta, shm_base) -> bool`
   - `Write(const T&) -> Error`
   - `Read(T&, ...) -> Error`
5. **`lpipe::LpipeContext`**:
   - `InitializeSender / InitializeReceiver`
   - `OpenTypedBuffer<T>(name) -> TypedCircularBuffer<T>`
6. **Error Codes**: Table mapping `lpipe::Error` values to meanings.
7. **Python Scripts**:
   - `validate.py <json>`
   - `lpipe_gen.py -i <json> -o <dir>`

## Test Commands

```bash
cd build
cmake -DCMAKE_BUILD_TYPE=Release ..
make -j
ctest --output-on-failure
./benchmark
```

## Success Criteria

1. `ctest --output-on-failure` passes **all** tests:
   - `test_shm`
   - `test_sync`
   - `test_circular_buffer`
   - `test_validate`
   - `test_generated`
   - `integration_test`
2. `integration_test` completes both sub-tests (`integration_vehicle_state` and `integration_diagnostics`) with zero failed assertions and child process exit code 0.
3. `benchmark` runs to completion with:
   - Zero missed or corrupted records reported.
   - Latency and throughput numbers printed.
   - Exit code 0.
4. `README.md`, `docs/architecture.md`, and `docs/api.md` are present, accurate, and free of broken internal references.
5. The full build completes with no compiler warnings at `-Wall -Wextra -Wpedantic`.
6. No external dependencies have been added to the project.
