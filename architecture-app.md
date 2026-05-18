# LPIPE Architecture Design

> **Note**: This file was the original `architecture.md` — the application-level architecture.
> It has been moved to `architecture-app.md`. For the CMake build system architecture,
> see [`architecture.md`](architecture.md).

## 1. Purpose & Problem Statement

**lpipe** is a zero-dependency, high-performance local IPC library for C++17. A **service-oriented architecture** where exactly one process (the **Provider**) owns a set of attributes and writes data into them via shared memory. One or more **Consumer** processes attach to the same shared memory region and read the data — they cannot write. A Python code generator reads a JSON configuration and emits C++ headers that define the attribute schemas, so building a new IPC channel requires no manual boilerplate.

Each JSON config produces exactly one POSIX shared memory region (e.g., `/lpipe_hvac`). Inside that region, each attribute carries structured records over a lock-free SPSC (Single Producer / Single Consumer) circular buffer. The buffer operates in **losing/drop-oldest mode**: the Provider always writes (never blocked), and slow Consumers automatically skip to the newest available record when they fall behind.

## 2. Use Cases & Functionalities

| # | Use Case | Description |
|---|----------|-------------|
| 1 | Define attributes | Author creates a JSON file listing attributes, each with a name, max record count, and a flat list of typed fields. The config includes a top-level `"name"` for the shared memory segment. |
| 2 | Validate configuration | A Python script checks JSON correctness: supported types, valid record counts, name length limits, bytes size limits, unique attribute names, required `"name"` field, and total SHM size ≤ 1 GiB. |
| 3 | Generate C++ headers | Python script emits POD structs, attribute metadata, `static_assert` guard, layout constants, `Provider`/`Consumer` wrapper classes, and config-specific umbrella headers. |
| 4 | Initialize Provider endpoint | Provider creates the SHM region, lays out attribute buffers, writes metadata, acquires config-level fcntl lock, initializes write/read counters. |
| 5 | Write a record (Provider) | Provider always writes — if buffer is full, the oldest record is overwritten (losing ring buffer). User data plus framework metadata (timestamp, counter) are written with release ordering. |
| 6 | Name-based write | Internal Provider supports human-readable attribute names: `provider.write_by_name("temperature", temp)`. |
| 7 | Type-safe write | Generated wrapper exposes compile-time-checked methods: `provider.write_temperature(temp)`. |
| 8 | Move-semantics write | Internal Provider accepts rvalue references: `provider.write(0, std::move(data))`. |
| 9 | Initialize Consumer endpoint | Consumer opens existing SHM region, validates layout, maps buffers, initializes read state. Attempting to write returns `Error::AccessDenied`. |
| 10 | Read a record (Consumer) | Consumer polls for new data, validates record counter, copies data, and advances read pointer. If the Consumer has fallen behind, it catches up by skipping to the oldest available record. |
| 11 | Name-based read | Internal Consumer: `consumer.read_by_name("temperature", temp)`. |
| 12 | Type-safe read | Generated wrapper: `consumer.read_temperature(temp)`. |
| 13 | Smart pointer read | Consumer receives data via `std::unique_ptr<T>`: `auto ptr = consumer.read_temperature_ptr()` — no manual allocation. |
| 14 | Resume after Provider crash | On detecting per-attribute `session_id` change, Consumers reset counter tracking. Provider resumes without destroying unread data. |
| 15 | Tear down | Each process unmaps and (if Provider) unlinks the SHM region on destruction. |

## 3. Building Blocks & Component Diagram

```
┌──────────────────────────────────────────────────────────────┐
│                     Application Code                          │
│  ┌───────────────────────────┐  ┌───────────────────────────┐ │
│  │     Process A (Provider)  │  │     Process B (Consumer)  │ │
│  │  #include lpipe_gen_      │  │  #include lpipe_gen_      │ │
│  │         _hvac_typed.hpp   │  │         _hvac_typed.hpp   │ │
│  │  lpipe_gen_hvac::Provider │  │  lpipe_gen_hvac::Consumer │ │
│  │                           │  │                           │ │
│  │  write_temperature(d)  ───┼──┼─► read_temperature(&d)    │ │
│  │  write_humidity(d)     ───┼──┼─► read_humidity(&d)       │ │
│  │  Provider can also read   │  │  Consumer cannot write    │ │
│  └──────────┬────────────────┘  └─────────┬─────────────────┘ │
│             │ wraps (unique_ptr)          │ wraps (unique_ptr)│
│  ┌──────────┴────────────────┐  ┌─────────┴─────────────────┐ │
│  │ lpipe::internal::Provider │  │ lpipe::internal::Consumer │ │
│  │                           │  │                           │ │
│  │  write(0, data)  ─────────┼──┼─► read(0, &data)         │ │
│  │  write_by_name("t", d) ───┼──┼─► read_by_name("t", &d)  │ │
│  │  read_ptr<T>(0) → uptr    │  │  read_ptr<T>(0) → uptr    │ │
│  └──────────┬────────────────┘  └─────────┬─────────────────┘ │
└─────────────┼─────────────────────────────┼───────────────────┘
              │                             │
    ╔═════════╧═════════════════════════════╧═══════════╗
    ║            lpipe Core Library (C++17)             ║
    ║  ┌─────────────────────────────────────┐         ║
    ║  │  lpipe::internal::TypedCircularBuffer<T>      ║
    ║  │  (lock-free SPSC losing ring buffer)│         ║
    ║  │  Counter state passed by reference  │         ║
    ║  ├─────────────────────────────────────┤         ║
    ║  │  lpipe::internal::Endpoint          │         ║
    ║  │  High-level RAII wrapper            │         ║
    ║  │  + name resolution (hash map)       │         ║
    ║  │  + write_by_name / read_by_name     │         ║
    ║  │  + read_ptr<T> (smart pointer)      │         ║
    ║  ├─────────────────────────────────────┤         ║
    ║  │  internal::Provider / Consumer      │         ║
    ║  │  Internal wrappers with all         │         ║
    ║  │  write/read/read_ptr overloads      │         ║
    ║  ├─────────────────────────────────────┤         ║
    ║  │  internal::ShmRegion (RAII posix shm)│        ║
    ║  ├─────────────────────────────────────┤         ║
    ║  │  Layout structures & Error codes    │         ║
    ║  └─────────────────────────────────────┘         ║
    ╚══════════════════════════════════════════════════╝
              │                             │
    ┌─────────┴──────────┐    ┌────────────┴────────────┐
    │  POSIX shm_open()  │    │  POSIX shm_open()       │
    │  mmap(MAP_SHARED)  │    │  mmap(MAP_SHARED)       │
    │  fcntl(F_SETLK)    │    │  (read-only access)     │
    └────────────────────┘    └─────────────────────────┘
              │                             │
    ╔═════════╧═════════════════════════════╧═══════════╗
    ║          /dev/shm/lpipe_<name>                    ║
    ║  ┌──────────────────────────────────────────┐    ║
    ║  │  Global Header (ShmHeader)                │    ║
    ║  │  Attribute Descriptors [0..N-1]           │    ║
    ║  │  ATTR 0 Circular Buffer + Meta            │    ║
    ║  │  ATTR 1 Circular Buffer + Meta            │    ║
    ║  │  ...                                      │    ║
    ║  └──────────────────────────────────────────┘    ║
    ╚══════════════════════════════════════════════════╝

  ┌──────────────────────────────────────────────────────┐
  │             lpipe Code Generator (Python 3.10+)      │
  │  ┌─────────────────┐   ┌────────────────────────┐   │
  │  │  schema.py       │   │  lpipe_gen.py           │   │
  │  │  (JSON validator)│   │  (header generator)     │   │
  │  │  + duplicate name│   │  + Provider/            │   │
  │  │    validation    │   │    Consumer gen         │   │
  │  └────────┬────────┘   └───────────┬────────────┘   │
  │           │                        │                 │
  │  ┌────────┴────────────────────────┴────────────┐   │
  │  │  Input: config/*.json                         │   │
  │  │  Output: generated/<name>/                    │   │
  │  │    ├── lpipe_gen_<attr>.hpp                   │   │
  │  │    ├── lpipe_gen_<name>_layout.hpp             │   │
  │  │    ├── lpipe_gen_<name>_all.hpp                │   │
  │  │    └── lpipe_gen_<name>_typed.hpp              │   │
  │  └──────────────────────────────────────────────┘   │
  └──────────────────────────────────────────────────────┘
```

### Component Descriptions

| Component | Namespace | Responsibility |
|-----------|-----------|---------------|
| `common.hpp` / `error.hpp` | `lpipe::` / `lpipe::internal::` | Fundamental types: `RecordHeader`, `AttributeDesc`, `ShmHeader`, `AttributeMeta`, `LPIPE_VERSION` (internal); `AttributeDef`, `ServiceConfig` (public); `Error` enum (public); `Role` enum (internal). |
| `shm.hpp` / `shm.cpp` | `lpipe::internal::` | RAII wrapper around `shm_open`/`mmap`/`munmap`/`shm_unlink`/`fcntl` lock; creates or opens a named shared-memory region. |
| `circular_buffer.hpp` | `lpipe::internal::` | Header-only lock-free SPSC ring buffer `TypedCircularBuffer<T>` with **losing/drop-oldest** semantics. |
| `src/endpoint.hpp` / `src/endpoint.cpp` | `lpipe::internal::` | `Endpoint` class: creates/opens SHM region, owns per-attribute counter state, provides `write`/`read` template methods. Includes `write_by_name`/`read_by_name` via runtime name-to-index map. Includes `write(T&&)` rvalue overload. Includes `read_ptr<T>()` returning `std::unique_ptr<T>`. |
| `src/provider.hpp` | `lpipe::internal::` | `internal::Provider` — internal wrapper exposing all write/read overloads. Owns an `Endpoint` by value. |
| `src/consumer.hpp` | `lpipe::internal::` | `internal::Consumer` — internal wrapper exposing all read overloads. Owns an `Endpoint` by value. |
| `scripts/schema.py` | — | Validates JSON config file: required fields, valid types, name uniqueness, size limits. |
| `scripts/lpipe_gen.py` | — | Reads validated JSON, emits C++ headers including typed wrapper header with `lpipe_gen_*::Provider`/`Consumer` classes. |
| `scripts/test_validation.py` | — | Validation unit tests covering schema validation rules. |
| `templates/` | — | Template strings for the generator: `attribute_hpp.tmpl`, `layout_hpp.tmpl`, `all_hpp.tmpl`, `typed_hpp.tmpl`. |

## 4. Shared-Memory Layout Design

```
 Offset 0
 ┌────────────────────────────────────────────┐
 │  ShmHeader                                 │  64 bytes (cache-line aligned)
 │    magic          : uint32_t (0x4C504950)  │
 │    version        : uint32_t               │  lpipe::internal::LPIPE_VERSION = 2
 │    attribute_count: uint32_t               │
 │    initialized    : atomic<uint32_t>       │  0=creating, 1=ready
 │    total_size     : uint64_t               │
 │    provider_pid   : uint32_t               │
 │    _reserved[32]  : uint8_t                │  (compiler pads to 64 bytes)
 ├────────────────────────────────────────────┤
 │  AttributeDesc[0]                          │  128 bytes each
 │    name[64]       : char                   │
 │    max_records    : uint32_t               │
 │    record_size    : uint32_t               │
 │    buffer_offset  : uint64_t               │
 │    meta_offset    : uint64_t               │
 │    _reserved[40]  : uint8_t                │
 ├────────────────────────────────────────────┤
 │  AttributeDesc[1..N-1]                     │
 ├────────────────────────────────────────────┤
 │  ATTR 0 DATA REGION                        │
 │  ┌──────────────────────────────────────┐  │
 │  │  Slot 0  (record_size bytes)         │  │
 │  │    RecordHeader (16 bytes)            │  │
 │  │    user_data[...]                    │  │
 │  ├──────────────────────────────────────┤  │
 │  │  Slot 1 ... Slot N-1                 │  │  N = max_records
 │  ├──────────────────────────────────────┤  │
 │  │  AttributeMeta (64 bytes, trailing)  │  │
 │  │    write_index  : atomic<uint32_t>   │  │
 │  │    read_index   : atomic<uint32_t>   │  │
 │  │    session_id   : atomic<uint64_t>   │  │
 │  │    _padding[48]                      │  │
 │  └──────────────────────────────────────┘  │
 ├────────────────────────────────────────────┤
 │  ATTR 1 DATA REGION                        │
 │  ...                                       │
 └────────────────────────────────────────────┘
```

### Record Header

```cpp
// In lpipe::internal:

struct RecordHeader {
    uint8_t   record_counter;   // 0–255, auto-incremented
    uint8_t   _reserved[7];     // padding
    uint64_t  tx_timestamp_ns;  // CLOCK_MONOTONIC_RAW
};
// sizeof(RecordHeader) == 16
```

## 5. Losing Ring Buffer Design (v3)

### 5.1 Rationale

In the original design, the Provider could return `Error::BufferFull` when the Consumer falls behind, forcing application-level backpressure handling. In many real-time data applications, the Provider **must never be blocked** — it should always be able to write the latest value. The Consumer can tolerate missing older records as long as it always receives the latest data.

### 5.2 Overwrite-on-Full Write Protocol

```
Provider write (losing mode):
1.  Load write_index (relaxed)
2.  slot = write_index % max_records
3.  hdr = &buffer[slot * record_size]
4.  memcpy user_data into hdr + sizeof(RecordHeader)
5.  next_counter = (next_counter + 1) & 0xFF
6.  hdr->record_counter = next_counter
7.  hdr->tx_timestamp_ns = clock_gettime(CLOCK_MONOTONIC_RAW)
8.  std::atomic_thread_fence(memory_order_release)
9.  write_index.store(write_index + 1, memory_order_release)
```

Key behavioral change: the protocol no longer checks `(wi - ri) >= max_records`. The Provider **always writes** — if the Consumer is behind, the slot being written to may still contain an unread record that will be overwritten.

### 5.3 Consumer Catch-Up Read Protocol

```
Consumer read (losing mode) — high-level:
1.  Load write_index (acquire)
2.  Load read_index (relaxed)
3.  IF write_index == read_index:
        return Error::BufferEmpty
4.  pending = write_index - read_index
5.  IF pending > max_records:
        // Consumer has fallen behind — records have been overwritten.
        uint32_t new_ri = write_index - max_records;
        read_index.store(new_ri, memory_order_release);
        ri = new_ri;
6.  slot = ri % max_records
7.  hdr = &buffer[slot * record_size]
8.  expected_counter = (expected_counter + 1) & 0xFF
9.  IF hdr->record_counter != expected_counter:
        // Genuine corruption (not catch-up, which was already handled)
        // return Error::CounterMismatch
10. memcpy user data from hdr + sizeof(RecordHeader)
11. timestamp_ns = hdr->tx_timestamp_ns
12. read_index.store(ri + 1, memory_order_release)
13. return Ok
```

### 5.4 Catch-Up Counter Synchronization

The catch-up logic is implemented directly in `TypedCircularBuffer::try_pop()`. After loading `wi` and `ri`, the method computes `available = wi - ri`. If `available > max_records_`:

1. Set `ri = wi - max_records_`
2. Store `ri` to `meta_->read_index` (release ordering)
3. Read the slot's `record_counter` at the new position
4. Set `expected_counter = (record_counter - 1) & 0xFF`
5. Proceed with normal counter increment + compare

After this sync, `expected_counter` matches the slot's counter, so the record is consumed normally with `Error::Ok`. **`CounterMismatch` is only returned for genuine corruption (not catch-up).**

### 5.5 API Impact

| Method | Old Behavior | New Behavior |
|--------|-------------|--------------|
| `TypedCircularBuffer::try_push()` | Returns `BufferFull` when full | Always succeeds; overwrites oldest slot |
| `TypedCircularBuffer::push()` | Yields on `BufferFull` | Simply calls `try_push()` (never blocks) |
| `TypedCircularBuffer::try_pop()` | Returns `BufferEmpty`/`CounterMismatch` | Same, plus auto catch-up when `wi - ri > max_records` |
| `internal::Provider::write()` | May return `BufferFull` | Never returns `BufferFull`; always succeeds |
| `internal::Consumer::read()` | Returns `BufferEmpty` on empty | Same; adds catch-up logic |

The `Error::BufferFull` constant (-1) is **retained** in the enum for API backward compatibility but is never returned by the losing ring buffer.

### 5.6 Concurrent Safety

The losing ring buffer is **SPSC (Single Producer, Single Consumer)**:
- Only the Provider writes (advances `write_index`). No other process writes.
- Only one Consumer reads per attribute (advances `read_index`). Multiple Consumers on the same attribute are **not supported**.
- The catch-up skip in the Consumer uses `read_index.store()` which is only modified by the Consumer itself — no race with the Provider.

## 6. Name-Based & Typed API Abstraction (v3)

### 6.1 Design Goals

1. Users should not deal with raw integer indices — they are error-prone and fragile.
2. Attribute names are known at compile time (from generated code) and at runtime (from `AttributeDesc.name` in shared memory).
3. **Two access layers**: runtime name-based lookup (for flexibility) and compile-time type-safe wrappers (for safety).

### 6.2 Runtime Name-Based Lookup

The `Endpoint` class gains a `std::unordered_map<std::string, uint32_t>` that maps attribute name strings to array indices. Built once at construction from `AttributeDef` names — O(N) setup, O(1) lookup.

### 6.3 Compile-Time Generated Wrappers (public API)

The code generator emits a header (`lpipe_gen_<name>_typed.hpp`) containing `Provider` and `Consumer` wrapper classes in the `lpipe_gen_<name>` namespace. Each wraps an `lpipe::internal::Provider` or `lpipe::internal::Consumer` (owned via `std::unique_ptr` by default, or borrowed by reference for testing).

Each wrapper exposes one method per attribute — `write_ATTRNAME()`, `read_ATTRNAME()`, `read_ATTRNAME_ptr()` — with compile-time index hardcoding (no runtime lookup cost).

### 6.4 `lpipe::internal::Provider` / `lpipe::internal::Consumer` API Surface

Both `Provider` and `Consumer` expose:
- **Index-based** methods: `write(index, data)`, `read(index, &data)`, `read_ptr<T>(index)`
- **Name-based** methods: `write_by_name(name, data)`, `read_by_name(name, &data)`, `read_ptr_by_name(name)`
- **Smart pointer reads**: `read_ptr(index, &err)` for discriminated error handling
- **Accessors**: `count()`, `index_of(name)`, `header()`

`Provider` additionally has rvalue-reference `write()` overloads (SFINAE-constrained to avoid forwarding references capturing lvalues).

## 7. Smart Pointer / Move Semantics Design (v3)

### 7.1 Rvalue-Reference Write

`T&&` overloads on `Endpoint::write()`, `Provider::write()`, `Provider::write_by_name()`, and generated methods. All rvalue overloads use SFINAE (`!std::is_lvalue_reference_v<T>`) to prevent shadowing `const T&`.

### 7.2 Smart Pointer Read

`read_ptr<T>(index)` returns `std::unique_ptr<T>`. Value-initialized with `memset` for POD safety. Returns `nullptr` on error. Overload with `Error* out_err` enables discriminated error handling.

**Trade-off**: Heap allocation per read — acceptable for non-real-time consumers. For hot paths, prefer `read(index, T&)`.

## 8. Synchronization Strategy

### 8.1 Lock-Free SPSC Ring Buffer (Losing Mode)

Each attribute uses two monotonic atomic indices: `write_index` (Provider) and `read_index` (Consumer). The Provider never blocks. The Consumer auto-catches-up.

### 8.2 Provider Exclusivity (per config)

- Config-level `fcntl(F_SETLK, F_WRLCK)` on ShmHeader byte range `[0, 64)`.
- Lock auto-releases on process crash (fd closure).
- Compile with `-DLPIPE_NO_FCNTL_LOCK` if fcntl is unreliable on tmpfs.

### 8.3 Crash Recovery

1. Provider restarts → opens existing SHM, validates header.
2. Provider increments `AttributeMeta.session_id` on each attribute.
3. Provider resets local `next_counter = 0`.
4. Consumers detect `session_id` change → reset `expected_counter`.
5. Consumers continue reading new-session records.

### 8.4 Provider Can Also Read (Diagnostic Use Only)

Both Provider and Consumer can call `read()`. However, each attribute has a single `read_index` (SPSC protocol). Two processes reading the same attribute concurrently will race on `read_index`.

## 9. Data Structure Designs

### 9.1 Core Types

```cpp
// In lpipe::internal:
struct alignas(64) ShmHeader { ... };        // 64 bytes
struct AttributeDesc { ... };                // 128 bytes
struct RecordHeader { ... };                 // 16 bytes
struct alignas(64) AttributeMeta { ... };    // 64 bytes

// In lpipe:: (public):
struct AttributeDef { ... };                 // compile-time
struct ServiceConfig { ... };                // auto-generated
```

### 9.2 Endpoint::AttributeState

```cpp
struct AttributeState {
    uint8_t*        buffer_base;
    AttributeMeta*  meta;
    uint32_t        max_records;
    uint32_t        record_size;
    uint8_t         next_counter;          // Provider: local write counter
    uint8_t         expected_counter;      // Consumer: expected next counter
    uint64_t        last_seen_session_id;   // Consumer: detect Provider restart
};
```

### 9.3 Name-to-Index Map

`std::unordered_map<std::string, uint32_t>` populated once during construction, never modified afterward — concurrent reads across threads are safe.

## 10. JSON Schema Design

Validation rules in `scripts/schema.py`:
- Required `"version"` (must be `"1"`)
- Required `"name"` (valid C identifier, 1–63 chars)
- Required `"attributes"` array (non-empty, max 64 entries)
- Per-attribute: unique `"name"`, valid `"max_records"` (1–65536), non-empty `"fields"` array
- Per-field: unique `"name"` within attribute, supported `"type"` (`uint8`, `uint32`, `int32`, `float32`, `bytes`)
- `bytes` type requires `"size"` field (1–65536)
- Total SHM size ≤ 1 GiB

## 11. Code Generation Design

### 11.1 Generator Pipeline

```
config/<name>.json → schema.py (validates) → lpipe_gen.py (emits C++ headers)
                                                 ├── lpipe_gen_<attr>.hpp
                                                 ├── lpipe_gen_<name>_layout.hpp
                                                 ├── lpipe_gen_<name>_all.hpp
                                                 └── lpipe_gen_<name>_typed.hpp
```

## 12. Error Handling Strategy

| Level | Mechanism | Example |
|-------|-----------|---------|
| Constructor / init | Exceptions (`std::runtime_error`) | `shm_open` fails, layout mismatch |
| Provider startup — duplicate | Exception | Config-level fcntl lock failure |
| Runtime write (Consumer) | `lpipe::Error::AccessDenied` | Consumer calls `write()` |
| Runtime write (Provider) | Always succeeds (losing mode) | No more `BufferFull` |
| Runtime read | `lpipe::Error` return code | `BufferEmpty`, `CounterMismatch` |
| Name lookup failure | `lpipe::Error::InvalidArg` | Unknown attribute name |
| Smart pointer read failure | `nullptr` return | `BufferEmpty`, `CounterMismatch` |
| Smart pointer read (discriminated) | `nullptr` + `Error*` out parameter | `read_ptr(index, &err)` |
| Layout validation | Exception (`std::runtime_error`) | `LayoutMismatch` |
| Destructor | No-throw; errors logged | `shm_unlink` failure is non-fatal |

### Error Code Definitions

```cpp
enum class Error : int32_t {
    Ok              =  0,
    BufferFull      = -1,   // Retained for API compat; never returned in losing mode
    BufferEmpty     = -2,
    CounterMismatch = -4,
    ShmCreateFailed = -10,
    ShmOpenFailed   = -11,
    ShmTruncFailed  = -12,
    ShmMapFailed    = -13,
    ShmLockFailed   = -14,
    InvalidArg      = -20,
    InvalidLayout   = -21,
    LayoutMismatch  = -22,
    AccessDenied    = -30,
};
```

## 13. Cross-Cutting Concepts

### 13.1 Memory Ordering

| Operation | Ordering | Rationale |
|-----------|----------|-----------|
| `write_index.store(wi+1)` | `release` | Makes all data writes visible to Consumer |
| `write_index.load()` (Consumer) | `acquire` | Ensures visibility of Provider's data writes |
| `read_index.store(ri+1)` | `release` | Communicates progress to Provider |
| `read_index.load()` (Provider) | `acquire` | Consistent view of Consumer progress |
| `std::atomic_thread_fence` | `release` | Before `write_index` advance |
| `session_id.load()` (Consumer) | `acquire` | Ensures visibility of session change |
| `session_id.store()` (Provider) | `release` | Makes session increment visible to Consumers |

### 13.2 Signal Safety

- **write()**: Interrupted between data write and `write_index` advance → slot unrevealed, safe.
- **read()**: Interrupted during memcpy → partial data detected by counter check on retry.
- **Counter state**: local to each process — signal-safe.
- **Destructor**: No-throw guarantee; kernel cleans up on process exit.

### 13.3 Counter Wrap

Counters are `uint8_t` (0–255). Wrap via `(counter + 1) & 0xFF`. Consistent across wrap boundaries.

## 14. Technology Stack

| Layer | Technology | Notes |
|-------|-----------|-------|
| Language | C++17 | `std::atomic`, `std::unique_ptr`, `if constexpr` |
| Build | CMake 3.25+ | `add_custom_target` for code generation |
| IPC | POSIX shm (`shm_open`/`mmap`) | `/dev/shm` on Linux |
| Locking | `fcntl(F_SETLK)` advisory lock | Provider exclusivity |
| Code generation | Python 3.10+ (`json`, `string.Template`, `dataclasses`) | Zero external Python deps |
| Testing | CTest + C++ `fork()` | Fork-based integration tests |
| Benchmarks | Google Benchmark (optional) | `LPIPE_BUILD_BENCHMARKS` flag |
| Platform | Linux | POSIX shared memory requirement |

## 15. Directory Tree

```
lpipe/
├── CMakeLists.txt
├── README.md
├── architecture.md                   # CMake build system architecture (NEW)
├── architecture-app.md               # This file — application-level architecture
├── LICENSE
│
├── examples/
│   ├── config/
│   │   ├── hvac.json
│   │   └── ego.json
│   ├── bcm_example.cpp
│   ├── esp_example.cpp
│   └── ivi_example.cpp
│
├── include/lpipe/
│   ├── common.hpp                    # AttributeDef, ServiceConfig (lpipe::)
│   ├── error.hpp                     # lpipe::Error enum
│   └── internal.hpp                  # Single re-export header for all lpipe::internal symbols
│
├── src/
│   ├── internal_types.hpp            # ShmHeader, AttributeDesc, RecordHeader, AttributeMeta
│   ├── circular_buffer.hpp           # lpipe::internal::TypedCircularBuffer<T>
│   ├── shm.hpp                       # lpipe::internal::ShmRegion RAII class
│   ├── endpoint.hpp                  # lpipe::internal::Endpoint (header-only templates)
│   ├── provider.hpp                  # lpipe::internal::Provider
│   ├── consumer.hpp                  # lpipe::internal::Consumer
│   ├── shm.cpp
│   └── endpoint.cpp                  # Endpoint constructor, layout, name-to-index map
│
├── scripts/
│   ├── schema.py                     # JSON validation
│   ├── lpipe_gen.py                  # Code generator
│   └── test_validation.py            # Validation unit tests
│
├── templates/
│   ├── attribute_hpp.tmpl
│   ├── layout_hpp.tmpl
│   ├── all_hpp.tmpl
│   └── typed_hpp.tmpl
│
├── tests/
│   ├── test_shm.cpp
│   ├── test_circular_buffer.cpp
│   ├── test_generated.cpp
│   └── test_integration.cpp
│
├── benchmarks/
│   ├── bench_latency.cpp
│   └── bench_throughput.cpp
│
└── tools/
    └── lpipe_cleanup.cpp
```
