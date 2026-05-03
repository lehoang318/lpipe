# lpipe Implementation Plan

## Overview

`lpipe` is a dependency-free C++17 Local IPC library using POSIX shared memory. Processes communicate through typed interfaces defined in JSON. Each interface is backed by a circular buffer in shared memory. The library auto-calculates shared memory layout, abstracts POSIX shm details, and provides lock-free(ish) per-slot synchronization.

## Architecture

### Shared Memory Layout

The shared memory area is laid out sequentially as follows (all offsets are 64-byte aligned to avoid false sharing):

```
+--------------------------------------------------+
| GlobalHeader (40 bytes, padded to 64)            |
+--------------------------------------------------+
| InterfaceMetadata[0]                              |
| InterfaceMetadata[1]                              |
| ...                                               |
| InterfaceMetadata[num_interfaces - 1]             |
+--------------------------------------------------+
| (padding to 64-byte alignment)                    |
+--------------------------------------------------+
| Interface 0 Data: Record[slot 0]                  |
|                   Record[slot 1]                  |
|                   ...                             |
|                   Record[slot max_records-1]      |
+--------------------------------------------------+
| (padding to 64-byte alignment)                    |
+--------------------------------------------------+
| Interface 1 Data: Record[slot 0]                  |
|                   ...                             |
+--------------------------------------------------+
```

### Record Structure

Each record consists of a fixed 16-byte internal header followed by the user-defined struct:

```
+--------------------------------------------------+
| RecordHeader (16 bytes)                           |
|   - tx_timestamp_ns: uint64_t                     |
|   - sync: uint32_t  (0=empty, 1=writing, 2=ready) |
|   - record_counter: uint8_t (0-255, auto-inc)     |
|   - padding: uint8_t[3]                           |
+--------------------------------------------------+
| UserStruct (size computed from JSON schema)       |
+--------------------------------------------------+
```

**Layout rationale:** `tx_timestamp_ns` is placed first to avoid internal padding. A `uint64_t` requires 8-byte alignment; placing it after `uint32_t sync` would insert 4 bytes of padding and expand the struct to 24 bytes. The ordering above yields exactly 16 bytes with `alignas(8)`.

### Synchronization Model

- **One sender and one receiver per interface.** This assumption allows a simple per-slot atomic state machine.
- The sender writes into the next slot, waits until the slot is `empty` (0), acquires it (`writing`=1), writes payload + header, then marks it `ready` (2).
- The receiver polls the next slot. If `ready` (2), it reads payload, verifies the record counter is consecutive, marks the slot `empty` (0), and advances.
- Record counter wrapping (0-255) is expected; non-consecutive values signal data loss.
- Memory ordering is enforced via `__atomic` builtins (sequentially consistent for state transitions, release/acquire where appropriate).

### Workflow

1. User writes a JSON configuration file defining all interfaces.
2. `scripts/validate.py` validates the JSON.
3. `scripts/lpipe_gen.py` generates C++ headers (`lpipe_gen_*.hpp`) containing user structs, interface metadata, and typed buffer aliases.
4. Application code includes generated headers and links against `liblpipe_core.a`.
5. Sender process initializes shared memory using the generated metadata.
6. Receiver process attaches to the same shared memory by name.
7. Both sides communicate via `lpipe::TypedCircularBuffer<T>`.

## Component Breakdown

| Component | Files | Responsibility |
|-----------|-------|----------------|
| Common Types | `include/lpipe/common.hpp` | GlobalHeader, RecordHeader, InterfaceMetadata, InterfaceDef, errors |
| Shared Memory | `include/lpipe/shm.hpp`, `src/shm.cpp` | POSIX shm create/open/map/unlink; layout calculation |
| Synchronization | `include/lpipe/sync.hpp`, `src/sync.cpp` | Atomic spinlocks, per-slot state machine, nanosecond timestamp |
| Circular Buffer | `include/lpipe/circular_buffer.hpp`, `src/circular_buffer.cpp` | Per-interface circular buffer: Write, Read, TryWrite, TryRead |
| JSON Validation | `scripts/validate.py` | Validate JSON schema, field types, limits, uniqueness |
| Code Generation | `scripts/lpipe_gen.py`, `templates/interface.hpp.in` | Generate C++ headers from validated JSON |
| High-Level API | `include/lpipe/lpipe.hpp` | ShmManager wrapper, convenience context class |
| Tests | `tests/*.cpp`, `tests/*.py` | Unit tests, integration tests, benchmarks |
| Build System | `CMakeLists.txt` | Library, tests, examples, code-generation custom commands |

## Iteration Roadmap

| Iteration | Focus | Key Deliverables |
|-----------|-------|------------------|
| **1** | Core Infrastructure | Shared memory abstraction, circular buffer, sync primitives, JSON validation, unit tests |
| **2** | Code Generation & Build | Python generator, C++ template rendering, CMake integration, typed buffer wrappers, example programs |
| **3** | Integration & Quality | Multi-process integration tests, latency/throughput benchmarks, documentation |

## Dependencies Between Iterations

- **Iteration 2 depends on Iteration 1**: code generation produces structs that rely on `common.hpp`, `circular_buffer.hpp`, and `shm.hpp`.
- **Iteration 3 depends on Iteration 2**: integration tests use the generated headers and the CMake build to compile sender/receiver binaries.
- Circular buffer tests in Iteration 1 must pass before Iteration 2 can reliably integrate typed wrappers.
- JSON validation in Iteration 1 must pass before Iteration 2 can safely feed configs into the generator.

## Testing Strategy

### Unit Tests (Iteration 1)
- **C++ tests**: Minimal custom assertion macros (no external test framework). Each test is a `main()` that runs sub-tests and prints PASS/FAIL.
  - `test_shm`: Create, map, write/read header, unlink, idempotency.
  - `test_sync`: Spinlock acquire/release, two-thread counter stress test.
  - `test_circular_buffer`: Single-threaded write/read, wrap-around, counter integrity, backpressure (full buffer), corruption detection.
- **Python tests**: `unittest` from stdlib.
  - `test_validate.py`: Valid config, empty struct, bad types, invalid max_records, duplicate names.

### Generated Code Tests (Iteration 2)
- `test_generated.cpp`: Compiles generated headers, initializes sender+receiver contexts, writes/reads typed structs, verifies field values.

### Integration Tests (Iteration 3)
- `tests/integration_test.cpp`: Uses `fork()` to spawn sender and receiver. Sender writes 100,000 records; receiver verifies 100% consecutive counters and payload integrity. Communicates result back via pipe.
- `tests/benchmark.cpp`: Fork-based benchmark. Measures end-to-end latency (sender timestamp vs receiver timestamp) and throughput over 1,000,000 records.

### Success Criteria
- All `ctest` targets pass.
- Zero missed records in integration test.
- Benchmark average latency < 1,000 ns per message (best-effort target; exact number may vary by hardware).

## Assumptions & Constraints

1. **One sender, one receiver per interface.** Multi-sender or multi-receiver scenarios are out of scope; the sync primitive is a simple per-slot state machine.
2. **8-bit record counter limitation.** A full lap of 256 records without the receiver reading cannot be distinguished from no new data. The receiver relies on consecutiveness, not absolute sequence numbers.
3. **Co-located processes.** Both processes run on the same machine with the same endianness and pointer size.
4. **No external dependencies.** Only C++17 standard library, POSIX APIs (`shm_open`, `mmap`, `ftruncate`, `clock_gettime`), and Python 3.10+ stdlib.
5. **GCC compiler.** Primary target is GCC on Linux. Code uses GCC `__atomic` builtins for explicit memory ordering in shared memory.
6. **Shared memory cleanup.** The OS does not automatically remove POSIX shared memory segments on process exit. Users must call `Unlink()` or use `shm_unlink` manually. The test suite cleans up after itself.
7. **Atomic lock-freedom.** We assume `uint32_t` atomic operations are lock-free on the target hardware (true for x86_64 and AArch64).
8. **Cache-line alignment.** Data sections are aligned to 64 bytes to prevent false sharing between interfaces.
