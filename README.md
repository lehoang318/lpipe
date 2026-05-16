# lpipe — Local IPC Library (v2)

A zero-dependency, high-performance local IPC library for C++17. A **service-oriented architecture** where exactly one process (**Owner**) writes structured data into named shared-memory interfaces. One or more **Reader** processes attach to the same shared-memory region and read the data — they cannot write. A Python code generator reads a JSON configuration and emits C++ headers that define the interface schemas — no manual boilerplate required.

## Features

- **Service-oriented model** — One Owner process per config writes all interfaces; Readers read all interfaces. No per-interface mixed roles.
- **Multi-config support** — A process can read from multiple configs (e.g., hvac + ego) simultaneously via multiple `Endpoint` instances.
- **Lock-free SPSC ring buffer** with monotonic atomic indices (no `ready_flag`, no kernel transitions in the fast path)
- **JSON-driven code generation** — define your interfaces once, generate type-safe C++ headers with `static_assert` size guards. Config-specific filenames (`lpipe_gen_<name>_all.hpp`) allow safe multi-config includes.
- **Config-level `name` field** — the JSON `"name"` key becomes the shared memory segment name (e.g., `"hvac"` → `/lpipe_hvac`)
- **Per-interface crash recovery** — after Owner restart, unread records are preserved and counter sequences resume via per-interface `session_id`
- **Owner exclusivity** — config-level `fcntl(F_SETLK)` advisory lock prevents duplicate Owner processes (can be disabled with `LPIPE_NO_FCNTL_LOCK` on systems where fcntl on tmpfs is unreliable)
- **Layout validation** — the Reader verifies shared-memory descriptors against compile-time definitions
- **Compile-time size guards** — `static_assert` catches Python/C++ `sizeof` mismatches at build time
- **Signal safety** — data structure operations are safe under signal delivery
- **Zero external dependencies** — C++ standard library, POSIX, and Python stdlib only
- **RAII cleanup** — `ShmRegion` stores the shm name and calls `shm_unlink` on destruction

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
- **Linux** (POSIX shared memory; `fcntl` byte-range locking support varies by kernel — see Build Options)

## Quick Start

### 1. Define your interfaces (JSON)

Create `config/hvac.json`:

```json
{
  "version": "1",
  "name": "hvac",
  "interfaces": [
    {
      "name": "temperature",
      "max_records": 64,
      "attributes": [
        { "name": "value", "type": "float32" }
      ]
    },
    {
      "name": "humidity",
      "max_records": 64,
      "attributes": [
        { "name": "value", "type": "float32" }
      ]
    }
  ]
}
```

The `"name"` field becomes the shared memory segment name `/lpipe_hvac`.

### 2. Generate headers and build

```bash
mkdir build && cd build
cmake ..       # Runs code generator for all configs (hvac + ego), then sets up build
make           # Builds core library, tests, and all examples
```

The CMake build automatically runs `lpipe_gen.py` for each config file (`config/hvac.json`, `config/ego.json`) via the `generate_lpipe_hvac` and `generate_lpipe_ego` custom targets. You can also run the generator manually:

```bash
# Generate hvac headers
python3 scripts/lpipe_gen.py config/hvac.json generated/hvac/
# Generate ego headers
python3 scripts/lpipe_gen.py config/ego.json generated/ego/
```

Generated output per config:
```
generated/<name>/
├── lpipe_gen_<iface>.hpp          # Per-interface struct definition
├── lpipe_gen_<name>_layout.hpp    # InterfaceDef array, offsets, kShmName
└── lpipe_gen_<name>_all.hpp       # Umbrella include
```

### 3. Clean up stale shared memory (if needed)

```bash
./build/tools/lpipe_cleanup
# or manually:
rm -f /dev/shm/lpipe_*
```

### 4. Run Owner and Reader

```bash
# Terminal 1 — Owner (bcm writes hvac data)
./build/examples/bcm_example &

# Terminal 2 — Owner (esp writes ego data)
./build/examples/esp_example &

# Terminal 3 — Reader (ivi reads hvac + ego data)
./build/examples/ivi_example
```

Or run all three in a single terminal (see `examples/README.md` for details).

## Usage Overview

### Owner Process (writes all interfaces)

```cpp
#include "lpipe_gen_hvac_all.hpp"
#include "lpipe/endpoint.hpp"

int main() {
    // Define interface defs (InterfaceDef, no per-interface role)
    const lpipe::InterfaceDef defs[] = {
        lpipe_gen_hvac::kInterfaceDef_temperature,
        lpipe_gen_hvac::kInterfaceDef_humidity,
        lpipe_gen_hvac::kInterfaceDef_air_quality,
    };

    // Create Owner endpoint (writes ALL interfaces, can also read for diagnostics)
    lpipe::Endpoint ep(defs, 3, lpipe::Role::Owner,
                        lpipe_gen_hvac::kShmName);

    // Write data
    lpipe_gen_hvac::temperature temp{};
    temp.value = 22.5f;
    lpipe::Error err = ep.write(0, temp);
    if (err == lpipe::Error::BufferFull) {
        // Handle backpressure — reader is too slow
    }

    // Owner can also read its own data (diagnostic use — only when no Reader
    // is concurrently calling read() on the same interface)
    lpipe_gen_hvac::temperature readback{};
    err = ep.read(0, readback);
    if (err == lpipe::Error::Ok) {
        printf("Read back: %.1f\n", readback.value);
    }

    return 0;
}
```

### Reader Process (reads all interfaces, cannot write)

```cpp
#include "lpipe_gen_hvac_all.hpp"
#include "lpipe/endpoint.hpp"

int main() {
    const lpipe::InterfaceDef defs[] = {
        lpipe_gen_hvac::kInterfaceDef_temperature,
        lpipe_gen_hvac::kInterfaceDef_humidity,
        lpipe_gen_hvac::kInterfaceDef_air_quality,
    };

    // Create Reader endpoint (reads ALL interfaces, cannot write)
    lpipe::Endpoint ep(defs, 3, lpipe::Role::Reader,
                        lpipe_gen_hvac::kShmName);

    while (true) {
        lpipe_gen_hvac::temperature temp{};
        lpipe::Error err = ep.read(0, temp);
        if (err == lpipe::Error::Ok) {
            printf("Temperature: %.1f\n", temp.value);
        }
        // ... poll other interfaces
    }
}
```

### Multi-Config Reader (reading from multiple services)

```cpp
// Read from both hvac and ego configs — include both umbrellas
#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_ego_all.hpp"

// hvac endpoint
const lpipe::InterfaceDef hvac_defs[] = {
    lpipe_gen_hvac::kInterfaceDef_temperature,
    lpipe_gen_hvac::kInterfaceDef_humidity,
    lpipe_gen_hvac::kInterfaceDef_air_quality,
};
lpipe::Endpoint hvac_ep(hvac_defs, 3, lpipe::Role::Reader,
                         lpipe_gen_hvac::kShmName);

// ego endpoint
const lpipe::InterfaceDef ego_defs[] = {
    lpipe_gen_ego::kInterfaceDef_wheel_speeds,
    lpipe_gen_ego::kInterfaceDef_brake_states,
};
lpipe::Endpoint ego_ep(ego_defs, 2, lpipe::Role::Reader,
                        lpipe_gen_ego::kShmName);
```

Filenames are config-specific (`lpipe_gen_hvac_all.hpp`, `lpipe_gen_ego_all.hpp`), so each `#pragma once` guards independently — no collision when including both.

## API Reference

### Role Enum

```cpp
enum class Role : uint8_t {
    Owner  = 0,   // Creates/owns the shm, writes ALL interfaces, can also read
    Reader = 1,   // Opens existing shm, reads ALL interfaces (cannot write)
};
```

### Endpoint

```cpp
class Endpoint {
public:
    // Construct an endpoint with a single role for all interfaces.
    // Takes InterfaceDef array directly (InterfaceConfig removed in v2).
    Endpoint(const InterfaceDef* defs, uint32_t count,
             Role role, const char* shm_name);
    ~Endpoint();

    // Write a record. Only valid for Role::Owner.
    // Returns Error::AccessDenied if role is Reader.
    template<typename T> Error write(uint32_t index, const T& data);

    // Read a record. Valid for both Owner and Reader.
    // Owner-read is intended for diagnostic use when no Reader is actively
    // consuming the same interface (SPSC invariant: only one consumer per interface).
    template<typename T> Error read(uint32_t index, T& data,
                                    uint64_t* out_timestamp_ns = nullptr,
                                    uint8_t*  out_counter = nullptr);

    Role     role() const noexcept;
    uint32_t count() const noexcept;
    const ShmHeader* header() const;
};
```

### Error Codes

| Code | Value | Description |
|------|-------|-------------|
| `Ok` | 0 | Success |
| `BufferFull` | -1 | No free slots for writing (reader too slow, buffer wrapped) |
| `BufferEmpty` | -2 | No data available for reading |
| `CounterMismatch` | -4 | Record counter mismatch (Owner restart or buffer wrap — re-sync expected_counter) |
| `ShmCreateFailed` | -10 | Failed to create shared memory |
| `ShmOpenFailed` | -11 | Failed to open shared memory |
| `ShmTruncFailed` | -12 | Failed to set shared memory size |
| `ShmMapFailed` | -13 | Failed to mmap shared memory |
| `ShmLockFailed` | -14 | fcntl lock acquisition failed (another Owner for this config) |
| `InvalidArg` | -20 | Invalid argument |
| `InvalidLayout` | -21 | Invalid shared memory layout |
| `LayoutMismatch` | -22 | InterfaceDesc mismatch between endpoints |
| `AccessDenied` | -30 | Reader attempted to write |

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
│   ├── hvac.json                     # HVAC config (owned by bcm)
│   └── ego.json                      # EGO config (owned by esp)
│
├── include/lpipe/
│   ├── common.hpp                    # ShmHeader, InterfaceDesc, RecordHeader, InterfaceMeta, InterfaceDef, Role enum
│   ├── error.hpp                     # Error enum
│   ├── circular_buffer.hpp           # TypedCircularBuffer<T> (header-only)
│   ├── shm.hpp                       # ShmRegion RAII class
│   └── endpoint.hpp                  # Endpoint class (single Role per config)
│
├── src/
│   ├── CMakeLists.txt
│   ├── shm.cpp
│   └── endpoint.cpp
│
├── scripts/
│   ├── schema.py                     # JSON validation (validates "name" field)
│   ├── lpipe_gen.py                  # Code generator (emits kShmName, config-specific filenames)
│   └── test_validation.py            # Validation tests
│
├── templates/
│   ├── interface_hpp.tmpl            # Per-interface header template
│   ├── layout_hpp.tmpl               # Layout header template (includes kShmName)
│   └── all_hpp.tmpl                  # Umbrella include template (config-specific filename)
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
│   ├── README.md
│   ├── bcm_example.cpp               # Owner of hvac config
│   ├── esp_example.cpp               # Owner of ego config
│   └── ivi_example.cpp               # Reader of both hvac and ego
│
├── benchmarks/
│   ├── CMakeLists.txt
│   ├── bench_latency.cpp
│   └── bench_throughput.cpp
│
└── tools/
    └── lpipe_cleanup.cpp             # Stale shm cleanup utility
```

## JSON Configuration Reference

```json
{
  "version": "1",          // Required, must be "1"
  "name": "service_name",  // Required, valid C identifier, 1-63 chars
  "interfaces": [           // Required, non-empty array (max 64)
    {
      "name": "iface_name", // Required, valid C identifier, 1-63 chars, unique
      "max_records": 64,    // Required, integer 1-65536
      "attributes": [       // Required, non-empty array
        {
          "name": "field",  // Required, valid C identifier, unique within interface
          "type": "uint8",  // Required: uint8 | uint32 | int32 (signed) | float32 (IEEE 754 single) | bytes
          "size": 256       // Required for 'bytes' type, integer 1-65536
        }
      ]
    }
  ]
}
```

## Build Options

| Option | Default | Description |
|--------|---------|-------------|
| `CMAKE_BUILD_TYPE` | (empty) | Set to `Release` for optimized builds (`-O3 -march=native`) |
| `LPIPE_BUILD_BENCHMARKS` | `OFF` | Set to `ON` to build benchmark executables |
| `LPIPE_NO_FCNTL_LOCK` | (not set) | Skip fcntl lock check. Use in single-process testing or on systems where fcntl on `/dev/shm` (tmpfs) is unreliable. |

### fcntl Lock Limitation

On Linux, `fcntl()` advisory locks on `/dev/shm` files (backed by `tmpfs`) may be silently ignored on some kernel versions or configurations. If you observe duplicate Owner processes starting without `ShmLockFailed`, define `LPIPE_NO_FCNTL_LOCK` and rely on operational discipline (only one Owner per config). The `owner_pid` field in `ShmHeader` provides an additional advisory check.

**Known safe environments**: Linux 5.4+ with default `tmpfs` configuration.

## License

MIT — see [LICENSE](./LICENSE)
