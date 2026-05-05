# lpipe — Local IPC Library

A zero-dependency, high-performance local IPC library for C++17. Two processes communicate through typed interfaces backed by a single shared-memory region. **Each process can be both a sender and a receiver on different interfaces.** Each interface carries structured records over a lock-free SPSC circular buffer. A Python code generator reads a JSON configuration and emits C++ headers that define the interface schemas — no manual boilerplate required.

## Features

- **Lock-free SPSC ring buffer** with monotonic atomic indices (no `ready_flag`, no kernel transitions in the fast path)
- **JSON-driven code generation** — define your interfaces once, generate type-safe C++ headers with `static_assert` size guards
- **Per-interface roles** — each process declares its role (Sender or Receiver) per interface via `InterfaceConfig` arrays. A process can be Sender on some interfaces and Receiver on others.
- **Per-interface crash recovery** — after a sender restart for a given interface, unread records are preserved and counter sequences resume via per-interface `session_id`. Different interfaces can have their senders crash and restart independently.
- **Per-interface sender exclusivity** — byte-range `fcntl(F_SETLK)` advisory locks prevent two processes from being sender on the same interface. Different processes can simultaneously be senders on different interfaces.
- **Layout validation** — the opening Endpoint verifies shared-memory descriptors against compile-time definitions (magic, version, interface count, per-interface name/max_records/record_size)
- **Compile-time size guards** — `static_assert` catches Python/C++ `sizeof` mismatches at build time
- **`static_assert` lock-free atomics** — build fails on platforms where `std::atomic<uint32_t>` or `std::atomic<uint8_t>` are not lock-free
- **Signal safety** — data structure operations are safe under signal delivery (see Signal Safety section)
- **Zero external dependencies** — C++ standard library, POSIX, and Python stdlib only
- **RAII cleanup** — `ShmRegion` stores the shm name and calls `shm_unlink` on destruction; file descriptors closed on Endpoint destruction release fcntl locks automatically

## Supported Data Types

| JSON `type` | C++ Type    | `sizeof` |
|-------------|-------------|----------|
| `uint8`     | `uint8_t`   | 1        |
| `uint32`    | `uint32_t`  | 4        |
| `int32`     | `int32_t`   | 4        |
| `float32`   | `float`     | 4        |
| `bytes`     | `uint8_t[N]`| N (1–65536) |

## Prerequisites

- **GCC 13+** (or any C++17 compiler with lock-free `std::atomic`)
- **CMake 3.25+**
- **Python 3.10+**
- **Linux** (POSIX shared memory, `fcntl` byte-range locking on tmpfs)

## Quick Start

### 1. Define your interfaces (JSON)

Create a configuration file, e.g. `config/my_interfaces.json`:

```json
{
  "version": "1",
  "interfaces": [
    {
      "name": "vehicle_state",
      "max_records": 64,
      "attributes": [
        { "name": "speed_mps", "type": "float32" },
        { "name": "gear",      "type": "uint8" },
        { "name": "rpm",       "type": "uint32" }
      ]
    },
    {
      "name": "commands",
      "max_records": 32,
      "attributes": [
        { "name": "cmd_id",   "type": "uint32" },
        { "name": "payload",  "type": "bytes", "size": 256 }
      ]
    }
  ]
}
```

### 2. Generate headers

```bash
python3 scripts/lpipe_gen.py config/my_interfaces.json generated/
```

### 3. Build

```bash
mkdir build && cd build
cmake ..
make
```

### 4. Run examples

```bash
./examples/example_endpoint_A &
./examples/example_endpoint_B
```

## Usage Overview

Each process creates a single `Endpoint`, declaring its role for every interface via `InterfaceConfig` arrays:

```cpp
#include "lpipe_gen_all.hpp"
#include "lpipe/endpoint.hpp"

// Process A: sender of vehicle_state (interface 0), receiver of commands (interface 1)
int main() {
    lpipe::InterfaceConfig configs[] = {
        { lpipe_gen::kInterfaceDef_vehicle_state, lpipe::Role::Sender   },
        { lpipe_gen::kInterfaceDef_commands,       lpipe::Role::Receiver },
    };

    lpipe::Endpoint endpoint(configs, 2, "/lpipe_myapp");

    // Write on interface 0 (vehicle_state — our sender role)
    lpipe_gen::vehicle_state state{};
    state.speed_mps = 12.5f;
    state.gear = 3;
    state.rpm = 2500;
    endpoint.write(0, state);

    // Read on interface 1 (commands — our receiver role)
    lpipe_gen::commands cmd{};
    uint64_t timestamp_ns;
    lpipe::Error err = endpoint.read(1, cmd, &timestamp_ns);

    return 0;
}
```

```cpp
// Process B: receiver of vehicle_state (interface 0), sender of commands (interface 1)
int main() {
    lpipe::InterfaceConfig configs[] = {
        { lpipe_gen::kInterfaceDef_vehicle_state, lpipe::Role::Receiver },
        { lpipe_gen::kInterfaceDef_commands,       lpipe::Role::Sender   },
    };

    lpipe::Endpoint endpoint(configs, 2, "/lpipe_myapp");

    // Read on interface 0 (vehicle_state — our receiver role)
    lpipe_gen::vehicle_state state{};
    uint64_t timestamp_ns;
    lpipe::Error err = endpoint.read(0, state, &timestamp_ns);
    // state.speed_mps == 12.5f

    // Write on interface 1 (commands — our sender role)
    lpipe_gen::commands cmd{};
    cmd.cmd_id = 42;
    endpoint.write(1, cmd);

    return 0;
}
```

## API Reference

### Endpoint

```cpp
class Endpoint {
public:
    Endpoint(const InterfaceConfig* configs, uint32_t count, const char* shm_name);
    ~Endpoint();

    // Write a record. Role must be Sender for this interface.
    template<typename T> Error write(uint32_t index, const T& data);

    // Read a record. Role must be Receiver for this interface.
    // On session_id change (sender restart), auto-resets expected_counter to 0.
    template<typename T> Error read(uint32_t index, T& data,
                                    uint64_t* out_timestamp_ns = nullptr,
                                    uint8_t*  out_counter = nullptr);

    Role     role(uint32_t index) const;
    uint32_t count() const noexcept;
    const ShmHeader* header() const;
};
```

### ShmRegion

```cpp
class ShmRegion {
public:
    enum class Mode {
        CreateOnly,    // O_CREAT | O_EXCL | O_RDWR — fails if exists
        OpenOnly,      // O_RDWR — fails if doesn't exist (retries with backoff)
        CreateOrOpen,  // tries CreateOnly, falls back to OpenOnly
        Recreate,      // O_CREAT | O_RDWR (no O_EXCL) + zero-init
    };

    ShmRegion(const char* name, size_t size, Mode mode, bool* out_created = nullptr);
    ~ShmRegion();

    void*       data() noexcept;
    size_t      size() const noexcept;
    bool        acquire_byte_range_lock(off_t offset, off_t length);
};
```

### Error Codes

| Code | Description |
|------|-------------|
| `Ok` | Success |
| `BufferFull` | No free slots for writing |
| `BufferEmpty` | No data available for reading |
| `CounterMismatch` | Record counter mismatch (session boundary or data corruption) |
| `ShmCreateFailed` | Failed to create shared memory |
| `ShmOpenFailed` | Failed to open shared memory |
| `ShmTruncFailed` | Failed to set shared memory size |
| `ShmMapFailed` | Failed to mmap shared memory |
| `ShmLockFailed` | fcntl lock acquisition failed (another sender for this interface) |
| `InvalidArg` | Invalid argument |
| `InvalidLayout` | Invalid shared memory layout |
| `LayoutMismatch` | InterfaceDesc mismatch between endpoints |

## Project Structure

```
lpipe/
├── CMakeLists.txt                    # Top-level CMake
├── LICENSE                           # MIT
├── README.md
├── architecture.md                   # Detailed architecture design
├── implementation-plan.md            # High-level implementation roadmap
├── iteration-1.md .. iteration-5.md  # Per-iteration detailed plans
│
├── config/
│   └── example_interfaces.json       # Example JSON configuration
│
├── include/lpipe/
│   ├── common.hpp                    # ShmHeader, InterfaceDesc, RecordHeader, InterfaceMeta, InterfaceDef, InterfaceConfig, Role enum
│   ├── error.hpp                     # Error enum
│   ├── circular_buffer.hpp           # TypedCircularBuffer<T> (header-only)
│   ├── shm.hpp                       # ShmRegion RAII class
│   └── endpoint.hpp                  # Endpoint class (per-interface roles)
│
├── src/
│   ├── CMakeLists.txt
│   ├── shm.cpp
│   └── endpoint.cpp
│
├── scripts/
│   ├── schema.py                     # JSON validation
│   ├── lpipe_gen.py                  # Code generator
│   └── test_validation.py            # Validation tests
│
├── templates/
│   ├── interface_hpp.tmpl            # Per-interface header template
│   ├── layout_hpp.tmpl               # Layout header template
│   └── all_hpp.tmpl                  # Umbrella include template
│
├── tests/
│   ├── CMakeLists.txt
│   ├── test_shm.cpp
│   ├── test_circular_buffer.cpp
│   ├── test_generated.cpp
│   └── test_integration.cpp
│
├── examples/
│   ├── CMakeLists.txt
│   ├── endpoint_A_example.cpp        # Process A: mixed sender/receiver roles
│   └── endpoint_B_example.cpp        # Process B: complementary roles
│
├── benchmarks/                       # Not built by default; enable with -DLPIPE_BUILD_BENCHMARKS=ON
│   ├── CMakeLists.txt
│   ├── bench_latency.cpp
│   └── bench_throughput.cpp
│
└── tools/
    └── lpipe_cleanup.cpp             # Stale shm cleanup utility
```

## Performance

- **One-way latency**: < 1 µs (push + pop) for small records (8–64 B) on modern x86-64
- **Throughput**: > 10M records/sec for small records with two processes on the same machine
- **No heap allocations**, no system calls, and no kernel transitions in the fast path (after initial setup)
- **Cache-friendly**: per-interface metadata on separate cache lines from data slots to avoid false sharing

Actual numbers depend on CPU frequency, memory hierarchy, and record size. See `benchmarks/` for measurement tools.

## Build Options

| Option | Default | Description |
|--------|---------|-------------|
| `CMAKE_BUILD_TYPE` | (none) | Set to `Release` for optimized builds (`-O3 -march=native`) |
| `LPIPE_BUILD_BENCHMARKS` | `OFF` | Set to `ON` to build benchmark executables |
| `LPIPE_NO_FCNTL_LOCK` | (not set) | Compile-time define: skip fcntl byte-range lock acquisition for sender exclusivity. Useful on NFS or in single-process testing environments where fcntl locks on shm fds may not work. Define via `target_compile_definitions` or `-DLPIPE_NO_FCNTL_LOCK`. |

## Crash Recovery

### How It Works

Each interface has its own `session_id` (stored in `InterfaceMeta`). When a sender process for a given interface crashes:

1. **The old sender's fcntl locks are automatically released** by the kernel when its file descriptors are closed.
2. **A new sender** restarts, acquires the per-interface byte-range fcntl lock, increments `InterfaceMeta.session_id`, writes its PID to `sender_pid`, and resets its local counter to 0. **Existing unread records are preserved** — the buffer is not zeroed.
3. **The receiver** for that interface detects the `session_id` change (via acquire-load on every `read()` call) and resets its `expected_counter` to 0 for that interface only. The receiver starts reading the new sender's records with counter=1.
4. **Other interfaces are completely unaffected** — their `session_id` hasn't changed, so their receivers continue processing normally.

### Key Properties

- Per-interface crash isolation: a crash on one interface does not affect data flow on other interfaces.
- No data loss on the sender side (unsent records may be lost, but already-written records remain in the buffer).
- Counter integrity after restart: new session starts at counter=1, receiver resets to match.
- Multiple interfaces can have their senders crash and restart independently and simultaneously.

### Best Practices

- If the receiver needs to drain old-session records before a new sender starts, the receiver should read until `BufferEmpty` before the new sender is launched.
- If stale old-session records are read after a session change, `CounterMismatch` is returned, correctly signaling a session boundary.

## Signal Safety

The lpipe data structures are designed to be safe under signal delivery (SIGINT, SIGTERM, SIGSEGV, etc.):

- **`write()`**: Writes user data, then issues a release fence, then advances `write_index`. If a signal occurs between data write and `write_index` advance, the slot remains in a "written but unrevealed" state — the receiver will never see it. Safe.
- **`read()`**: Loads `write_index` with acquire, which guarantees visibility of all prior sender stores. The counter check happens before `memcpy`. If a signal occurs during `memcpy`, partial data may be visible on retry but will be detected by counter check.
- **`next_counter`** is stored to shared memory BEFORE the release fence, so `write_index` and `next_counter` are always consistent from the receiver's perspective.
- **File descriptors** are closed by the kernel on process termination, automatically releasing all fcntl byte-range locks.

**Recommendation**: Install signal handlers that set a global volatile flag rather than calling `_exit()` from the handler. The creating process's `ShmRegion` destructor calls `shm_unlink`. If your process must terminate immediately, calling `_exit()` is safe — the kernel cleans up fds and locks.

## Cleanup

### Manual Cleanup

Stale shared memory segments in `/dev/shm/` can be removed manually:

```bash
rm /dev/shm/lpipe_*
```

### Using `lpipe_cleanup`

A cleanup utility is provided at `tools/lpipe_cleanup.cpp`:

```bash
# Build
g++ -std=c++17 -o lpipe_cleanup tools/lpipe_cleanup.cpp -lrt

# Dry-run (list stale segments)
./lpipe_cleanup

# Actually remove them
./lpipe_cleanup --force
```

### Programmatic Cleanup

Use `ShmRegion::Mode::Recreate` to overwrite any existing segment:

```cpp
lpipe::ShmRegion shm(shm_name, total_size, lpipe::ShmRegion::Mode::Recreate);
```

This creates or truncates the segment and zero-initializes it.

## Hardening & Compatibility

### `LPIPE_NO_FCNTL_LOCK`

On NFS or certain exotic filesystems, `fcntl` byte-range locks on shared-memory file descriptors may not work. Define `LPIPE_NO_FCNTL_LOCK` at compile time to skip the lock check:

```bash
cmake .. -DCMAKE_CXX_FLAGS="-DLPIPE_NO_FCNTL_LOCK"
```

This disables per-interface sender exclusivity enforcement. Use only in single-process testing or environments where fcntl locks on shm fds are known not to work.

### Size Overflow Protection

- The Python generator asserts that `kTotalShmSize` fits in `uint64_t` and does not exceed 1 GiB (1,073,741,824 bytes).
- The C++ Endpoint constructor also validates the computed total size against 1 GiB at runtime.

### Alignment

- `ShmHeader` and `InterfaceMeta` are declared with `alignas(64)` for cache-line alignment.
- `InterfaceMeta` members (`write_index`, `read_index`, `session_id`, `sender_pid`) are all lock-free atomics on x86-64.
- `static_assert` ensures `std::atomic<uint32_t>`, `std::atomic<uint64_t>`, and `std::atomic<uint8_t>` are lock-free.

## Limitations

- One sender and one receiver per interface. Multi-reader or multi-writer per interface is out of scope.
- A process CAN be both sender and receiver on different interfaces (e.g., send on itf0, receive on itf1).
- Two processes per shared memory region. No multi-process fan-out or fan-in beyond two.
- No networking — processes must be co-located on the same Linux machine.
- Blocking `push()`/`pop()` use spin-wait with `yield()` (no futex/eventfd). Suitable for tight producer-consumer loops; not suitable for low-power or event-driven use cases.
- The shared memory creator (sender of interface 0) must be started before the other process. The opener retries with exponential backoff (up to ~10 seconds).
- Total shared memory size limited to 1 GiB across all interfaces.

## JSON Configuration Reference

### Schema

```json
{
  "version": "1",          // Required, must be "1"
  "interfaces": [           // Required, non-empty array (max 64)
    {
      "name": "iface_name", // Required, valid C identifier, 1-63 chars, unique
      "max_records": 64,    // Required, integer 1-65536
      "attributes": [       // Required, non-empty array
        {
          "name": "field",  // Required, valid C identifier, unique within interface
          "type": "uint8",  // Required: uint8 | uint32 | int32 | float32 | bytes
          "size": 256       // Required for 'bytes' type, integer 1-65536
        }
      ]
    }
  ]
}
```

### Validation Rules

| Rule | Description |
|------|-------------|
| Top-level object | Config must be a JSON object |
| Version | Must be `"1"` |
| Interfaces | Non-empty array, max 64 entries |
| Name | 1-63 chars, valid C identifier, unique |
| max_records | 1-65536 |
| Attributes | Non-empty per interface |
| Type | One of: `uint8`, `uint32`, `int32`, `float32`, `bytes` |
| bytes.size | Required for bytes type, 1-65536 |
| Total records | Sum of max_records ≤ 2^31 |
| Total SHM size | ≤ 1 GiB |

## License

MIT — see [LICENSE](./LICENSE)
