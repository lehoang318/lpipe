# LPIPE Architecture Design v2

## 1. Purpose & Problem Statement

**lpipe** is a zero-dependency, high-performance local IPC library for C++17. A **service-oriented architecture** where exactly one process (the **Owner**) owns a set of interfaces and writes data into them via shared memory. One or more **Reader** processes attach to the same shared memory region and read the data — they cannot write. A Python code generator reads a JSON configuration and emits C++ headers that define the interface schemas, so building a new IPC channel requires no manual boilerplate.

Each JSON config produces exactly one POSIX shared memory region per config file (e.g., `/lpipe_hvac`). Inside that region, each interface carries structured records over a lock-free SPSC (Single Producer / Single Consumer) circular buffer.

**Key Simplification vs v1**: There is no more per-interface mixed roles. A process is either the **Owner** of a config (writes ALL interfaces in that config) or a **Reader** of that config (reads ALL interfaces). This eliminates the complexity of per-interface `sender_pid` tracking and byte-range fcntl locks within a single config.

## 2. Use Cases & Functionalities

| # | Use Case | Description |
|---|----------|-------------|
| 1 | Define interfaces | Author creates a JSON file listing interfaces, each with a name, max record count, and a flat list of typed attributes. The config also includes a top-level `"name"` field for the shared memory segment name. |
| 2 | Validate configuration | A Python script checks the JSON for structural correctness (no empty schemas, supported types only, valid record counts, name length limits, bytes size limits, required `"name"` field). |
| 3 | Generate C++ headers | The Python script emits C++ headers containing POD structs, interface metadata constants, `static_assert` size guards, circular-buffer type aliases, the shm name constant `kShmName`, and layout offsets. Each config gets config-specific filenames (`lpipe_gen_<name>_all.hpp`, `lpipe_gen_<name>_layout.hpp`) to avoid `#pragma once` collisions. |
| 4 | Initialize Owner endpoint | The Owner process creates the shared-memory region (with exclusive-create semantics or resume after crash), lays out all interface buffers, writes identifying metadata, initializes the write side (and read side for optional self-read) for all interfaces, and acquires a config-level fcntl lock to prevent duplicate Owners. |
| 5 | Write a record (Owner) | The Owner acquires the next free slot in any interface's circular buffer, writes user data + framework metadata (timestamp, counter), and advances the write index with a release barrier. |
| 6 | Initialize Reader endpoint | A Reader process opens the existing shared-memory region, validates the layout against compile-time expectations, and maps the same buffers. It initializes the read side for all interfaces (tracking session_id per interface for crash recovery). Attempting to write from a Reader returns `Error::AccessDenied`. |
| 7 | Read a record (Reader) | The Reader polls for new data on any interface, validates the record counter for integrity, copies user data, and advances the read pointer. The Owner can also read its own interfaces (e.g., for diagnostics), but only when no Reader is concurrently reading the same interface — see §5.6. |
| 8 | Resume after Owner crash | On detecting an Owner restart (via per-interface `session_id` change), all Readers reset their counter tracking for that interface independently. The new Owner detects stale segments and resumes without destroying unread data. |
| 9 | Tear down | Each process unmaps and (optionally, if Owner) unlinks the shared-memory region on destruction. |

## 3. Building Blocks & Component Diagram

```
┌──────────────────────────────────────────────────────────────┐
│                     Application Code                          │
│  ┌───────────────────────────┐  ┌───────────────────────────┐ │
│  │     Process A (Owner)     │  │     Process B (Reader)    │ │
│  │  #include lpipe_gen_all   │  │  #include lpipe_gen_all   │ │
│  │  lpipe::Endpoint          │  │  lpipe::Endpoint          │ │
│  │  Role::Owner              │  │  Role::Reader             │ │
│  │                           │  │                           │ │
│  │  write(0, data)  ─────────┼──┼─► read(0, &data)         │ │
│  │  write(1, data)  ─────────┼──┼─► read(1, &data)         │ │
│  │  Owner can also read      │  │  Reader cannot write      │ │
│  │  (only when no Reader     │  │                           │ │
│  │   active on that iface)   │  │                           │ │
│  └──────────┬────────────────┘  └─────────┬─────────────────┘ │
└─────────────┼─────────────────────────────┼───────────────────┘
              │                             │
    ╔═════════╧═════════════════════════════╧═══════════╗
    ║            lpipe Core Library (C++17)             ║
    ║  ┌─────────────────────────────────────┐         ║
    ║  │  TypedCircularBuffer<T>             │         ║
    ║  │  (lock-free SPSC ring buffer)       │         ║
    ║  │  Counter state passed by reference  │         ║
    ║  ├─────────────────────────────────────┤         ║
    ║  │  lpipe::Endpoint                    │         ║
    ║  │  (high-level RAII wrapper)          │         ║
    ║  │  Single Role per Endpoint           │         ║
    ║  ├─────────────────────────────────────┤         ║
    ║  │  ShmRegion (RAII posix shm)         │         ║
    ║  │  Stores name_ for shm_unlink        │         ║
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
    ║  │  Interface Descriptors [0..N-1]           │    ║
    ║  │  IFACE 0 Circular Buffer + Meta           │    ║
    ║  │  IFACE 1 Circular Buffer + Meta           │    ║
    ║  │  ...                                      │    ║
    ║  └──────────────────────────────────────────┘    ║
    ╚══════════════════════════════════════════════════╝

  ┌──────────────────────────────────────────────────────┐
  │             lpipe Code Generator (Python 3.10+)      │
  │  ┌─────────────────┐   ┌────────────────────────┐   │
  │  │  schema.py       │   │  lpipe_gen.py           │   │
  │  │  (JSON validator)│   │  (header generator)     │   │
  │  └────────┬────────┘   └───────────┬────────────┘   │
  │           │                        │                 │
  │  ┌────────┴────────────────────────┴────────────┐   │
  │  │  Input: config/*.json                         │   │
  │  │  Output: generated/lpipe_gen_<name>_*.hpp     │   │
  │  └──────────────────────────────────────────────┘   │
  └──────────────────────────────────────────────────────┘
```

### Component Descriptions

| Component | Responsibility |
|-----------|---------------|
| `common.hpp` / `error.hpp` | Fundamental types: `RecordHeader`, `InterfaceDesc`, `ShmHeader`, `InterfaceMeta`, `InterfaceDef`; `Role` enum (`Owner`, `Reader`); `Error` enum; lock-free atomic assertions |
| `shm.hpp` / `shm.cpp` | RAII wrapper around `shm_open`/`mmap`/`munmap`/`shm_unlink`/`fcntl` lock; creates or opens a named shared-memory region; stores the name for destructor cleanup |
| `circular_buffer.hpp` | Header-only lock-free SPSC ring buffer template `TypedCircularBuffer<T>` that operates directly on a mapped shared-memory slice. Counter state (`next_counter_` / `expected_counter_`) is passed by reference — **not stored as member** |
| `endpoint.hpp` / `endpoint.cpp` | `Endpoint` class that creates or opens the shared-memory region based on a single `Role`, owns per-interface counter arrays (both `next_counter` for Owner write and `expected_counter` for read), and provides `write`/`read` handles per interface. |
| `scripts/schema.py` | Validates the JSON config file (structural checks, type whitelist, record-count bounds, name length limits, byte-size limits, required `"name"` field). The `Config` dataclass now includes a `name` field. |
| `scripts/lpipe_gen.py` | Reads the validated JSON, emits C++ headers with POD structs, `static_assert` size guards, metadata constants, layout offset constants, `kShmName` constant, and buffer aliases. Per-interface headers are named `lpipe_gen_<iface>.hpp`; config-level headers use config-specific filenames (`lpipe_gen_<name>_layout.hpp`, `lpipe_gen_<name>_all.hpp`). |
| `templates/` | Template strings used by the generator (Python `string.Template`) |
| `CMakeLists.txt` hierarchy | Top-level build for the core library, tests, examples, benchmarks, and custom targets to invoke the Python generator for multiple config files; conditional `-lrt` linkage |

## 4. Shared-Memory Layout Design

Same as v1 — the layout is unchanged:

```
 Offset 0
 ┌────────────────────────────────────────────┐
│  ShmHeader                                 │  64 bytes (cache-line aligned)
│    magic          : uint32_t (0x4C504950)  │
│    version        : uint32_t               │  LPIPE_VERSION = 2
│    interface_count: uint32_t               │
│    initialized    : uint32_t               │  0=creating, 1=ready
│    total_size     : uint64_t               │
│    owner_pid      : uint32_t               │  PID of Owner process (renamed from creator_pid)
│    _reserved[32]  : uint8_t                │
 ├────────────────────────────────────────────┤
 │  InterfaceDesc[0]                          │  Per-interface descriptor
 │    name[64]       : char                   │  (aligned to 8 bytes)
 │    max_records    : uint32_t               │
 │    record_size    : uint32_t               │
 │    buffer_offset  : uint64_t               │
 │    meta_offset    : uint64_t               │
 │    _reserved[40]  : uint8_t                │  (128 bytes total per desc)
 ├────────────────────────────────────────────┤
 │  InterfaceDesc[1]                          │
 │  ...                                       │
 ├────────────────────────────────────────────┤
 │  (padding to 64-byte boundary if needed)   │
 ├────────────────────────────────────────────┤
 │  IFACE 0 DATA REGION                       │
 │  ┌──────────────────────────────────────┐  │
 │  │  Slot 0                              │  │  record_size bytes each
 │  │    RecordHeader (see below)           │  │
 │  │    user_data[...]                    │  │
 │  ├──────────────────────────────────────┤  │
 │  │  Slot 1                              │  │
 │  │  ...                                 │  │
 │  ├──────────────────────────────────────┤  │
 │  │  Slot N-1                            │  │  N = max_records
 │  ├──────────────────────────────────────┤  │
│  │  InterfaceMeta (trailing)            │  │  64 bytes, cache-line aligned
│  │    write_index  : atomic<uint32_t>   │  │
│  │    read_index   : atomic<uint32_t>   │  │
│  │    session_id   : atomic<uint64_t>   │  │
│  │    _padding[48]                      │  │  (was: sender_pid + next_counter + _padding[43])
│  └──────────────────────────────────────┘  │
 ├────────────────────────────────────────────┤
 │  IFACE 1 DATA REGION                       │
 │  ...                                       │
 └────────────────────────────────────────────┘
```

### Changes from v1

- **`LPIPE_VERSION` bumped to 2**: `InterfaceMeta` layout changes (removal of `sender_pid` and `next_counter`) are binary-incompatible. v1 and v2 segments are not forward/backward compatible.
- **`creator_pid` → `owner_pid`**: Renamed to reflect the service-oriented model. The Owner process writes its PID here.
- **`InterfaceMeta.sender_pid` removed**: Since only the Owner process writes to ALL interfaces, per-interface sender PID tracking is unnecessary. Byte-range fcntl locks per interface are also removed — a single config-level fcntl lock on the ShmHeader (bytes [0, 64)) replaces them.
- **`InterfaceMeta.next_counter` removed**: The `next_counter` persistence in shared memory was best-effort and is no longer needed. The Owner maintains per-interface counter state locally.
- **`InterfaceMeta._padding` enlarged**: The removed fields become padding (`_padding[48]`), keeping `InterfaceMeta` at 64 bytes. The field is consistently named `_padding[48]` in both code and diagrams.

### Design Rationale (retained from v1)

- **Descriptors before data**: Both processes read descriptors to learn buffer offsets.
- **Trailing metadata per interface**: Puts `write_index`/`read_index` on a separate cache line from data slots.
- **Monotonic indices**: `write_index` and `read_index` are `uint32_t` counters that increment monotonically.
- **Per-interface `session_id`**: Incremented by the Owner on each restart. Readers detect the change and reset counter tracking per interface independently.

### Record Header (unchanged)

```cpp
struct RecordHeader {
    uint8_t   record_counter;   // 0–255, auto-incremented by Owner
    uint8_t   _reserved[7];     // padding
    uint64_t  tx_timestamp_ns;  // CLOCK_MONOTONIC_RAW nanoseconds
};
```

## 5. Synchronization Strategy

### 5.1 Lock-Free SPSC Ring Buffer

Unchanged from v1. Each interface uses two monotonic atomic indices:
- `write_index` (owned by Owner; read by Reader with **acquire**)
- `read_index` (owned by Reader; read by Owner with **acquire**)

### 5.2 Owner Exclusivity (per config)

Since a single process (the Owner) writes ALL interfaces in a config, exclusivity is enforced at the config level:

- **Config-level fcntl lock**: The Owner acquires a `fcntl(F_SETLK, F_WRLCK)` advisory write-lock on the ShmHeader byte range `[0, sizeof(ShmHeader))` (64 bytes).
- If the lock fails (EAGAIN/EACCES), another process is already the Owner for this config → `Error::ShmLockFailed`.
- When the Owner crashes, its file descriptor is closed, releasing the lock automatically.
- **No per-interface locks needed**: Since all interfaces are owned by the same process, per-interface sender exclusivity is moot.

**Limitation**: `fcntl` advisory locks on `tmpfs` (the backing filesystem for `/dev/shm`) may be silently ignored on some Linux kernel versions. In environments where `fcntl` locking on shm is unreliable, compile with `-DLPIPE_NO_FCNTL_LOCK` and rely on operational discipline (only starting one Owner per config). The `owner_pid` field in `ShmHeader` provides an advisory check.

### 5.3 Shm Creation/Owning Semantics

- The **Owner** process uses `ShmRegion::Mode::CreateOrOpen`.
- The **Reader** process uses `ShmRegion::Mode::OpenOnly`.
- The Owner writes `owner_pid` into `ShmHeader`.
- No more "sender of first interface" creation rule — the concept of per-interface roles no longer exists. The Owner is always the creator of the shared memory.

### 5.4 Write Protocol (Owner)

```
1.  Load read_index   (memory_order_acquire)
2.  IF (write_index - read_index) == max_records:
        return Error::BufferFull
3.  slot = write_index % max_records
4.  hdr = &buffer[slot * record_size]
5.  memcpy user_data into hdr + sizeof(RecordHeader)
6.  next_counter = (next_counter + 1) & 0xFF
7.  hdr->record_counter = next_counter
8.  hdr->tx_timestamp_ns = clock_gettime(CLOCK_MONOTONIC_RAW)
9.  std::atomic_thread_fence(memory_order_release)
10. write_index.store(write_index + 1, memory_order_release)
```

**Counter wrap behavior**: `next_counter` is an 8-bit value (0–255). After step 6, counter wraps from 255 → 0. On the Reader side, `expected_counter` also wraps from 255 → 0, so the counter sequence correctly continues across the wrap. After exactly 256 writes, the counter returns to 0 which matches the initial reset value — this is harmless because the Reader always compares `(expected_counter + 1) & 0xFF` against the record's counter.

### 5.5 Read Protocol (Reader or Owner)

```
1.  Load write_index  (memory_order_acquire)
2.  IF write_index == read_index:
        return Error::BufferEmpty
3.  slot = read_index % max_records
4.  hdr = &buffer[slot * record_size]
5.  expected_counter = (expected_counter + 1) & 0xFF
6.  IF hdr->record_counter != expected_counter:
        return Error::CounterMismatch
7.  memcpy user data from hdr + sizeof(RecordHeader)
8.  timestamp_ns = hdr->tx_timestamp_ns
9.  read_index.store(read_index + 1, memory_order_release)
10. return {data, timestamp, Ok}
```

**Buffer wrap handling**: If the Owner writes faster than the Reader reads, the ring buffer wraps and old records are overwritten. The Reader detects this via `CounterMismatch` (step 6) because the record counter will not match the expected value. The Reader should handle `CounterMismatch` by re-syncing (resetting `expected_counter` and continuing to poll) rather than treating it as a fatal error. This is the same mechanism used for crash recovery.

### 5.6 Owner Can Also Read (Diagnostic Use Only)

The `read()` method is available to both Owner and Reader roles — there is no role-based restriction on `read()`. However, since each interface uses a single `read_index` (SPSC protocol), **only one consumer should call `read()` per interface at a time**.

The Owner's primary role is writing. Reading from the Owner endpoint is intended for diagnostic/debugging use cases where no Reader process is actively consuming that interface. If both the Owner and a Reader call `read()` on the same interface concurrently, the `read_index` will be advanced by both, causing data loss (records skipped) or double-reads.

**Best practice**: Use the Owner's `read()` only in single-process testing or diagnostic scenarios where you know no external Reader is attached. The `Endpoint` constructor initializes read-side state (`expected_counter`, `last_seen_session_id`) for all interfaces regardless of role, so the Owner is always ready to read if needed.

### 5.7 Crash Recovery

When the Owner restarts after a crash:

1. **Owner** uses `ShmRegion::Mode::CreateOrOpen`. Since the segment already exists, it opens the existing region.
2. **Owner** validates `ShmHeader`, acquires the config-level fcntl lock.
3. **Owner** increments `InterfaceMeta.session_id` on each interface (atomic release-store).
4. **Owner** resets local `next_counter = 0` on each interface.
5. **Readers** detect the `session_id` change per interface, reset `expected_counter = 0`, and continue reading the new Owner's records.

## 6. Data Structure Designs

### 6.1 Revised C++ Core Types

```cpp
// common.hpp
namespace lpipe {

static constexpr uint32_t LPIPE_VERSION = 2;  // bumped from 1 (InterfaceMeta layout changed)

enum class Role : uint8_t {
    Owner  = 0,   // Creates/owns the shm, writes ALL interfaces
    Reader = 1,   // Opens existing shm, reads ALL interfaces (cannot write)
};

struct alignas(64) ShmHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t interface_count;
    std::atomic<uint32_t> initialized;
    uint64_t total_size;
    uint32_t owner_pid;         // renamed from creator_pid
    uint8_t  _reserved[32];
};

// InterfaceDesc, RecordHeader — unchanged from v1

struct alignas(64) InterfaceMeta {
    std::atomic<uint32_t> write_index;
    std::atomic<uint32_t> read_index;
    std::atomic<uint64_t> session_id;
    uint8_t               _padding[48];  // was: sender_pid(4) + next_counter(1) + _padding[43]
};

// InterfaceDef — unchanged from v1

// InterfaceConfig is REMOVED in v2.
// The Endpoint constructor takes (const InterfaceDef* defs, uint32_t count,
//                                    Role role, const char* shm_name).
// Role is per-Endpoint, not per-interface.

} // namespace lpipe
```

### 6.2 Revised Endpoint Class

```cpp
namespace lpipe {

class Endpoint {
public:
    // defs:     array of InterfaceDef, one per interface.
    // count:    number of interfaces.
    // role:     Role::Owner or Role::Reader for the ENTIRE config.
    // shm_name: e.g., "/lpipe_hvac"
    //
    // Role::Owner:
    //   Creates or opens the shm, initializes write side and read side for
    //   all interfaces, acquires config-level fcntl lock on ShmHeader.
    //   Can write() and read().
    //
    // Role::Reader:
    //   Opens existing shm, initializes read side for all interfaces.
    //   Can only read(). write() returns Error::AccessDenied.
    Endpoint(const InterfaceDef* defs, uint32_t count,
             Role role, const char* shm_name);

    ~Endpoint();

    // Write a record to interface #index.
    // Only valid if role_ == Role::Owner.
    // If role_ == Role::Reader, returns Error::AccessDenied.
    template<typename T>
    Error write(uint32_t index, const T& data);

    // Read a record from interface #index.
    // Valid for both Owner and Reader roles.
    // IMPORTANT: only one process should call read() per interface at a time
    // (SPSC invariant). Owner-read is for diagnostic use when no Reader is attached.
    template<typename T>
    Error read(uint32_t index, T& data,
               uint64_t* out_timestamp_ns = nullptr,
               uint8_t*  out_counter = nullptr);

    Role     role() const noexcept;
    uint32_t count() const noexcept;
    const ShmHeader* header() const;

private:
    struct InterfaceState {
        uint8_t*        buffer_base;
        InterfaceMeta*  meta;
        uint32_t        max_records;
        uint32_t        record_size;
        uint8_t         next_counter;       // meaningful for Owner write
        uint8_t         expected_counter;   // meaningful for read (both Owner and Reader)
        uint64_t        last_seen_session_id; // for read: detect Owner restart
    };

    ShmRegion                    shm_;
    std::vector<InterfaceState>  interfaces_;
    uint32_t                     count_;
    Role                         role_;       // single role for entire config
};

} // namespace lpipe
```

**Key API changes from v1:**
- `Endpoint` constructor takes `(const InterfaceDef* defs, ...)` directly instead of `(const InterfaceConfig* configs, ...)`. `InterfaceConfig` is removed entirely since it was just a thin wrapper around `InterfaceDef` after removing the per-interface `Role`.
- `role()` returns the single `Role` (no index parameter).
- `write()` on a Reader endpoint returns `Error::AccessDenied`.
- `read()` is available to both Owner and Reader. Both roles have `expected_counter` and `last_seen_session_id` initialized in the constructor.
- `LPIPE_VERSION` is bumped from `1` to `2` due to `InterfaceMeta` layout changes.

### 6.3 Revised Python Data Models

```python
# scripts/schema.py

@dataclass
class Config:
    version: str
    name: str              # NEW: top-level name field
    interfaces: list[Interface]
```

The `Config` dataclass gains a `name` field, populated from the required top-level `"name"` key in the JSON.

## 7. Circular Buffer Design

Unchanged from v1. `TypedCircularBuffer<T>` remains header-only, counter state passed by reference. The `meta_->next_counter = next_counter` line in `try_push()` is removed — `next_counter` is now purely local to `Endpoint::InterfaceState`.

## 8. JSON Schema Design

### 8.1 File Format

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

### 8.2 Validation Rules (Updated)

| Rule | Check | Error Message |
|------|-------|---------------|
| Top-level is a JSON object | `isinstance(data, dict)` | "Config must be a JSON object" |
| `version` is `"1"` | `data["version"] == "1"` | "Unsupported config version" |
| `name` is a non-empty string, ≤ 63 chars, valid C identifier | `0 < len(name) <= 63 and is_valid_c_identifier(name)` | "Config name must be a valid identifier (1-63 chars)" |
| `interfaces` is a non-empty array | `isinstance(arr, list) and len(arr) > 0` | "interfaces must be a non-empty array" |
| Interface name is non-empty, ≤ 63 chars, valid C identifier | `0 < len(name) <= 63 and name.isidentifier()` | "Interface name must be a valid identifier (1-63 chars)" |
| Interface name is unique | `len(names) == len(set(names))` | "Duplicate interface name: X" |
| `max_records` is positive integer ≤ 65536 | `1 <= max_records <= 65536` | "max_records must be in [1, 65536]" |
| `attributes` is non-empty array | `len(attrs) > 0` | "Interface X has an empty attribute list" |
| Attribute name valid, unique | Checks | "Invalid/duplicate attribute name" |
| `type` is supported | Whitelist | "Unsupported type: X" |
| `bytes` type requires `size` | `1 <= size <= 65536` | "bytes attribute X requires size in [1, 65536]" |
| Total record count ≤ 2^31 | `sum(max_records) <= 2^31` | "Too many total records" |
| Total SHM size ≤ 1 GiB | Computed | "Total shared memory size exceeds 1 GiB" |

**Note on SHM size validation**: The Python validator uses a conservative page-aligned estimate (4096 bytes of padding) for the total size check, while the actual C++ layout code uses 64-byte alignment. The Python check is therefore stricter and may reject configs that would actually fit within 1 GiB but whose Python-estimated size exceeds it. This is deliberate — it ensures the Python validator never passes a config that would produce an oversized C++ layout.

### 8.3 Type Mapping (unchanged)

| JSON `type` | C++ Type | `sizeof` |
|-------------|----------|----------|
| `uint8` | `uint8_t` | 1 |
| `uint32` | `uint32_t` | 4 |
| `int32` | `int32_t` (signed) | 4 |
| `float32` | `float` (IEEE 754 single-precision) | 4 |
| `bytes` | `uint8_t arr[N]` | N (1–65536) |

## 9. Code Generation Design

### 9.1 Generator Pipeline

```
config/hvac.json (or config/ego.json)
         │
         ▼
   ┌─────────────┐
   │ schema.py    │  validates JSON → produces validated Config object (with name)
   └──────┬───────┘
          │
          ▼
   ┌─────────────┐
   │ lpipe_gen.py │  reads Config → emits C++ headers
   └──────┬───────┘
          │
          ▼
   generated/<name>/
     ├── lpipe_gen_<name>_all.hpp              (umbrella include, config-specific filename)
     ├── lpipe_gen_<iface>.hpp                 (per interface, same as v1)
     └── lpipe_gen_<name>_layout.hpp           (layout header, config-specific filename)
```

**Critical design decision**: `lpipe_gen_all.hpp` and `lpipe_gen_layout.hpp` are renamed to include the config name (`lpipe_gen_<name>_all.hpp` and `lpipe_gen_<name>_layout.hpp`) to prevent `#pragma once` collisions when a translation unit includes headers from multiple configs (e.g., the IVI example reading from both hvac and ego). The per-interface headers (`lpipe_gen_<iface>.hpp`) retain their v1 naming since per-interface names are unique within a config.

### 9.2 Generated Layout Header — New Constant

```cpp
namespace lpipe_gen_<name> {

constexpr const char* kShmName = "/lpipe_<name>";   // NEW: from config "name" field
// ... existing constants (kInterfaceCount, kAllInterfaceDefs, kTotalShmSize, offsets)

} // namespace lpipe_gen_<name>
```

### 9.3 CMake Changes

Multiple config files can each have their own `generate_*` custom target:
```cmake
add_custom_target(generate_lpipe_hvac ALL
    COMMAND python3 .../lpipe_gen.py .../config/hvac.json ${CMAKE_BINARY_DIR}/generated/hvac
    ...
)
add_custom_target(generate_lpipe_ego ALL
    COMMAND python3 .../lpipe_gen.py .../config/ego.json ${CMAKE_BINARY_DIR}/generated/ego
    ...
)
```

The old single `generate_lpipe` target is explicitly removed and replaced.

## 10. Multi-Config Scenario (ivi reading from both hvac and ego)

A process can create **multiple `Endpoint` instances** — one per config. For example, the `ivi` process creates two Reader endpoints:

```cpp
// ivi reads from hvac config
const lpipe::InterfaceDef hvac_defs[] = {
    lpipe_gen_hvac::kInterfaceDef_temperature,
    lpipe_gen_hvac::kInterfaceDef_humidity,
    lpipe_gen_hvac::kInterfaceDef_air_quality,
};
lpipe::Endpoint hvac_ep(hvac_defs, 3, lpipe::Role::Reader,
                         lpipe_gen_hvac::kShmName);

// ivi reads from ego config
const lpipe::InterfaceDef ego_defs[] = {
    lpipe_gen_ego::kInterfaceDef_wheel_speeds,
    lpipe_gen_ego::kInterfaceDef_brake_states,
};
lpipe::Endpoint ego_ep(ego_defs, 2, lpipe::Role::Reader,
                        lpipe_gen_ego::kShmName);
```

The `ivi` process polls both endpoints for new data.

### Namespace Isolation

Since multiple configs generate C++ headers that would collide (e.g., both might have a `kInterfaceCount` constant), each config's generated headers use a **config-specific namespace**: `lpipe_gen_hvac` for hvac, `lpipe_gen_ego` for ego. This requires the generator to emit the namespace based on the config name. The namespace is derived from the config `"name"` field: `lpipe_gen_<name>`.

### Including Multiple Configs

Because generated filenames are now config-specific (`lpipe_gen_hvac_all.hpp`, `lpipe_gen_ego_all.hpp`), a translation unit that references multiple configs can simply include both umbrellas:

```cpp
#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_ego_all.hpp"
```

With appropriate include directories (`-I build/generated/hvac -I build/generated/ego`), both headers resolve correctly and `#pragma once` works independently for each unique filename.

## 11. Error Handling Strategy

| Level | Mechanism | Example |
|-------|-----------|---------|
| Constructor / initialization | Exceptions (`std::runtime_error`, `std::invalid_argument`) | `ShmRegion` throws if `shm_open` fails |
| Owner startup — duplicate Owner | Exception (`std::runtime_error`) | Config-level fcntl lock failure |
| Runtime write (Reader) | `lpipe::Error::AccessDenied` | `write()` called on Reader endpoint |
| Runtime write (Owner, buffer full) | `lpipe::Error::BufferFull` | `try_push()` returns `Error::BufferFull` |
| Runtime read | `lpipe::Error` return code | `BufferEmpty`, `CounterMismatch` |
| Layout validation | Exception (`std::runtime_error`) | `LayoutMismatch` |
| Fatal (assertion-like) | `std::terminate` / `static_assert` | Non-lock-free atomics |
| Destructor | No-throw guarantee; errors logged to stderr | `shm_unlink` failure is non-fatal |

### Error Code Definitions

```cpp
enum class Error : int32_t {
    Ok              =  0,
    BufferFull      = -1,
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
    AccessDenied    = -30,   // Reader attempted to write
};
```

## 12. Signal Safety, Cleanup, Compatibility

Unchanged from v1.

## 13. Example Configs

### config/hvac.json (Owned by `bcm`)
```json
{
  "version": "1",
  "name": "hvac",
  "interfaces": [
    { "name": "temperature",  "max_records": 64, "attributes": [{"name": "value", "type": "float32"}] },
    { "name": "humidity",     "max_records": 64, "attributes": [{"name": "value", "type": "float32"}] },
    { "name": "air_quality",  "max_records": 64, "attributes": [{"name": "value", "type": "uint32"}] }
  ]
}
```

### config/ego.json (Owned by `esp`)
```json
{
  "version": "1",
  "name": "ego",
  "interfaces": [
    {
      "name": "wheel_speeds",
      "max_records": 64,
      "attributes": [
        {"name": "fl", "type": "float32"},
        {"name": "fr", "type": "float32"},
        {"name": "rl", "type": "float32"},
        {"name": "rr", "type": "float32"}
      ]
    },
    {
      "name": "brake_states",
      "max_records": 64,
      "attributes": [
        {"name": "fl", "type": "uint8"},
        {"name": "fr", "type": "uint8"},
        {"name": "rl", "type": "uint8"},
        {"name": "rr", "type": "uint8"}
      ]
    }
  ]
}
```
