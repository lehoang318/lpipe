# LPIPE Architecture Design

## 1. Purpose & Problem Statement

**lpipe** is a zero-dependency, high-performance local IPC library for C++17. Two processes communicate through typed interfaces backed by a single shared-memory region. Each interface carries structured records over a lock-free SPSC (Single Producer / Single Consumer) circular buffer. **A process can be both a sender and a receiver on different interfaces.** A Python code generator reads a JSON configuration and emits C++ headers that define the interface schemas, so building a new IPC channel requires no manual boilerplate.

## 2. Use Cases & Functionalities

| # | Use Case | Description |
|---|----------|-------------|
| 1 | Define interfaces | Author creates a JSON file listing interfaces, each with a name, max record count, and a flat list of typed attributes |
| 2 | Validate configuration | A Python script checks the JSON for structural correctness (no empty schemas, supported types only, valid record counts, name length limits, bytes size limits) |
| 3 | Generate C++ headers | The same (or companion) Python script emits C++ headers containing POD structs, interface metadata constants, `static_assert` size guards, and circular-buffer type aliases |
| 4 | Initialize endpoint (creator) | A process whose role is **Sender** on the first interface (itf0) creates the shared-memory region (with exclusive-create semantics), lays out all interface buffers, and writes identifying metadata. For interfaces where its role is Sender, it initializes the write side (counter, sender PID, session ID). For interfaces where its role is Receiver, it initializes the read side. |
| 5 | Write a record | For each interface where a process acts as Sender, it acquires the next free slot in that interface's circular buffer, writes user data + framework metadata (timestamp, counter), and advances the write index with a release barrier |
| 6 | Initialize endpoint (opener) | A process whose role is **Receiver** on the first interface opens the existing shared-memory region, validates the layout against compile-time expectations, and maps the same buffers. It then initializes Sender or Receiver state per interface based on its per-interface roles. |
| 7 | Read a record | For each interface where a process acts as Receiver, it polls for new data, validates the record counter for integrity, copies user data, and advances the read pointer with a release barrier |
| 8 | Resume after sender crash | On detecting a sender restart for a given interface (via per-interface session_id change), the receiver resets its counter tracking for that interface only. The new sender detects stale segments and resumes without destroying unread data. **Different interfaces can have their senders restart independently** (e.g., the sender of itf0 crashes and restarts, while the sender of itf1 is unaffected). |
| 9 | Tear down | Each process unmaps and (optionally) unlinks the shared-memory region on destruction |

---

## 3. Building Blocks & Component Diagram

```
┌───────────────────────────────────────────────────────────────┐
│                     Application Code                          │
│  ┌───────────────────────────┐  ┌───────────────────────────┐ │
│  │     Process A             │  │     Process B             │ │
│  │  #include gen hpp         │  │  #include gen hpp         │ │
│  │  lpipe::Endpoint          │  │  lpipe::Endpoint          │ │
│  │                           │  │                           │ │
│  │  Role per interface:      │  │  Role per interface:      │ │
│  │    itf0: Sender ──────────┼──┼─► itf0: Receiver          │ │
│  │    itf1: Receiver ◄───────┼──┼── itf1: Sender            │ │
│  │    itf2: Sender ──────────┼──┼─► itf2: Receiver          │ │
│  │                           │  │                           │ │
│  │  (owns per-iface counter  │  │  (owns per-iface counter  │ │
│  │   state: next_counter     │  │   state: expected_counter │ │
│  │   for sender roles,       │  │   for receiver roles,     │ │
│  │   expected_counter        │  │   next_counter for        │ │
│  │   for receiver roles)     │  │   sender roles)           │ │
│  └──────────┬────────────────┘  └─────────┬─────────────────┘ │
└─────────────┼─────────────────────────────┼───────────────────┘
              │                             │
    ╔═════════╧═════════════════════════════╧═══════════╗
    ║            lpipe Core Library (C++17)             ║
    ║  ┌─────────────────────────────────────┐         ║
    ║  │  TypedCircularBuffer<T>             │         ║
    ║  │  (lock-free SPSC ring buffer)       │         ║
    ║  │  Counter state passed by reference  │         ║
    ║  │  — not stored as member             │         ║
    ║  ├─────────────────────────────────────┤         ║
    ║  │  lpipe::Endpoint                    │         ║
    ║  │  (high-level RAII wrapper)          │         ║
    ║  │  Owns per-interface counter arrays  │         ║
    ║  │  for both sender & receiver roles   │         ║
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
    │  fcntl(F_SETLK)    │    │  fcntl(F_SETLK)         │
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
  │             lpipe Code Generator (Python 3.10+)       │
  │  ┌─────────────────┐   ┌────────────────────────┐    │
  │  │  schema.py       │   │  lpipe_gen.py           │    │
  │  │  (JSON validator)│   │  (header generator)     │    │
  │  └────────┬────────┘   └───────────┬────────────┘    │
  │           │                        │                  │
  │  ┌────────┴────────────────────────┴────────────┐    │
  │  │  Input: config/interfaces.json                │    │
  │  │  Output: generated/lpipe_gen_*.hpp            │    │
  │  └──────────────────────────────────────────────┘    │
  └──────────────────────────────────────────────────────┘
```

### Component Descriptions

| Component | Responsibility |
|-----------|---------------|
| `common.hpp` / `error.hpp` | Fundamental types: `RecordHeader`, `InterfaceDesc`, `ShmHeader`, `InterfaceMeta`, `InterfaceDef`, `Error` enum; `Role` enum; lock-free atomic assertions |
| `shm.hpp` / `shm.cpp` | RAII wrapper around `shm_open`/`mmap`/`munmap`/`shm_unlink`/`fcntl` lock; creates or opens a named shared-memory region; stores the name for destructor cleanup |
| `circular_buffer.hpp` | Header-only lock-free SPSC ring buffer template `TypedCircularBuffer<T>` that operates directly on a mapped shared-memory slice. Counter state (`last_counter_` / `expected_counter_`) is passed by reference — **not stored as member** |
| `endpoint.hpp` / `endpoint.cpp` | `Endpoint` class that creates or opens the shared-memory region based on per-interface role declarations, owns per-interface counter arrays (both `next_counter` for sender roles and `expected_counter` for receiver roles), and provides `write`/`read` handles per interface |
| `scripts/schema.py` | Validates the JSON config file (structural checks, type whitelist, record-count bounds, name length limits, byte-size limits) |
| `scripts/lpipe_gen.py` | Reads the validated JSON, emits C++ headers with POD structs, `static_assert` size guards, metadata constants, layout offset constants, and buffer aliases |
| `templates/` | Template strings used by the generator (Python `string.Template`) |
| `CMakeLists.txt` hierarchy | Top-level build for the core library, tests, examples, benchmarks, and a custom target to invoke the Python generator; conditional `-lrt` linkage |

---

## 4. Shared-Memory Layout Design

The entire shared-memory region is a single contiguous block of bytes. Offsets are computed at creation time so both processes agree on the layout without negotiation.

```
 Offset 0
 ┌────────────────────────────────────────────┐
│  ShmHeader                                 │  64 bytes (cache-line aligned)
│    magic          : uint32_t (0x4C504950)  │
│    version        : uint32_t               │
│    interface_count: uint32_t               │
│    initialized    : uint32_t               │  0=creating, 1=ready (set after
│    total_size     : uint64_t               │   all desc & meta written)
│    creator_pid    : uint32_t               │  PID of process that created shm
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
 │  (padding to page boundary if needed)      │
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
│  │    session_id   : atomic<uint64_t>   │  │  per-interface, incremented on
│  │    sender_pid   : atomic<uint32_t>   │  │  each sender restart
│  │    next_counter : uint8_t            │  │  persisted for crash recovery
│  │    _padding[43]                      │  │
 │  └──────────────────────────────────────┘  │
 ├────────────────────────────────────────────┤
 │  IFACE 1 DATA REGION                       │
 │  ...                                       │
 └────────────────────────────────────────────┘
```

### Design Rationale

- **Descriptors before data**: Both processes read descriptors to learn buffer offsets before mapping their typed views, without pointer fixups.
- **Trailing metadata per interface**: Puts `write_index`/`read_index` on a separate cache line from the data slots to avoid false sharing between writer and reader.
- **Fixed-size descriptor table**: The number of interfaces is known from `interface_count`. No dynamic allocation inside shared memory.
- **Monotonic indices**: `write_index` and `read_index` are `uint32_t` counters that increment monotonically (wrapping at 2^32 is handled by unsigned arithmetic). The slot index is `index % max_records`.
- **Per-interface `session_id`**: Each interface has its own `session_id` in `InterfaceMeta`. Incremented by the sender of that interface on each restart. Allows the receiver of that interface to detect sender restart and reset counter tracking — **independently per interface**. Different senders can crash and restart without affecting other interfaces.
- **Per-interface `sender_pid`**: Stores the PID of the sender for **this specific interface**. Enables detection of multiple-sender conflicts per interface. Must be checked before claiming sender role.
- **`creator_pid` in ShmHeader**: Stores the PID of the process that originally created the shared memory region (the sender of interface[0]). Used for debugging and ownership tracking. **This field is historical** — it is written once on creation and never updated; after a creator crash and restart, `creator_pid` may refer to a dead PID and must not be used for liveness checks.
- **`next_counter` in InterfaceMeta**: Updated on every `try_push` with the sender's current counter value. Serves as a best-effort marker of the last written record's counter. On actual sender restart (new `session_id`), the counter sequence is reset to 1 — `next_counter` is not used to resume the old sequence across sessions.
- **`initialized` in ShmHeader**: Set from 0 to 1 by the shm creator after all `InterfaceDesc` entries and `InterfaceMeta` objects have been fully written. The opener spin-waits until `initialized == 1` before validating descriptors, eliminating the startup race where an opener could read partially-initialized layout data.
- **`InterfaceDesc.name` null-termination**: `name[64]` is always null-terminated by the creator (using `strncpy(name, src, 63); name[63] = '\0'`). The receiver validates that descriptors agree with compile-time `InterfaceDef` constants, including the name string.

### Record Header (per slot)

```cpp
// No atomic members — synchronization is provided by the write_index
// release-fence + release-store, and the read_index acquire-load.
struct RecordHeader {
    uint8_t   record_counter;   // 0–255, auto-incremented by sender
    uint8_t   _reserved[7];     // padding
    uint64_t  tx_timestamp_ns;  // CLOCK_MONOTONIC_RAW nanoseconds
};
// Total: 16 bytes, aligned to 8
```

Slot layout on disk: `[RecordHeader (16 bytes)][user_data (0+ bytes, padded to alignment)]`

`record_size` in the descriptor equals `sizeof(RecordHeader) + sizeof(UserStruct)`, rounded up to `alignof(UserStruct)`.

---

## 5. Synchronization Strategy

### 5.1 Lock-Free SPSC Ring Buffer

The design is a **bounded, lock-free, single-producer single-consumer** ring buffer using only two monotonic atomic indices per interface:

- `write_index` (owned by sender; read by receiver with **acquire**)
- `read_index` (owned by receiver; read by sender with **acquire**)

No mutexes, no spinlocks, no kernel transitions in the fast path. The per-slot `ready_flag` has been **removed** — it is redundant with the monotonic-index protocol and introduces spurious `NotReady` failures (see §5.5 for the formal justification).

Data visibility is guaranteed by the release-acquire pairing on `write_index` and `read_index`, combined with a release fence in the writer before advancing `write_index`.

### 5.2 Per-Interface Sender Exclusivity

Since a single shared-memory region contains multiple interfaces, and each interface may have **different** sender processes, a single global fcntl lock on the shm fd is insufficient. Instead:

- **`sender_pid` in `InterfaceMeta`**: Tracks which process is currently the sender for a given interface. When a process claims the sender role for interface N, it writes its PID into `InterfaceMeta[N].sender_pid`. A value of `0` means no sender is currently active (e.g., after crash).
- **Byte-range fcntl locks per interface**: Each interface's `InterfaceMeta` region (64 bytes at `meta_offset`) is protected by a `fcntl(F_SETLK, F_WRLCK)` advisory lock on that specific byte range of the shm fd. This prevents two processes from simultaneously claiming the sender role for the same interface.
  - The process acquiring the sender role for interface N tries to acquire a write lock on `[meta_offset, meta_offset + 64)`.
  - If the lock fails (EAGAIN/EACCES), another process is already sender for that interface → `Error::ShmLockFailed`.
  - When a process crashes, its file descriptor is closed, releasing all byte-range locks automatically.

**Key benefit**: Process A can be the sender for interface 0 and interface 2, while Process B is simultaneously the sender for interface 1 — all within the same shared memory region.

### 5.3 Shm Creation/Owning Semantics

- The process that is the **Sender of the first interface (interface index 0)** is responsible for creating and initializing the shared memory region.
- That process uses `ShmRegion::Mode::CreateOrOpen`.
- The other process (whose role for interface 0 is Receiver) uses `ShmRegion::Mode::OpenOnly`.
- The creating process writes `creator_pid` into `ShmHeader`.
- **Precondition**: Valid endpoint configurations MUST designate exactly one process as `Role::Sender` for interface index 0. If both processes specify `Receiver` for interface 0, both will use `OpenOnly` and retry forever (or until timeout). The `Endpoint` constructor should validate this and throw or assert.
- **Startup race protection**: After creating the shm region and writing `ShmHeader`, the creator writes all `InterfaceDesc` entries and `InterfaceMeta` objects, then sets `ShmHeader.initialized` to 1 with a release-store. The opener spin-reads `initialized` with acquire-load before validating descriptors, preventing the race where the opener reads partially-initialized layout data.

### 5.4 Write Protocol (Sender of a given interface)

```
1.  Load read_index   (memory_order_acquire)
2.  IF (write_index - read_index) == max_records:
        return Error::BufferFull   // or spin-wait in blocking mode
3.  slot = write_index % max_records
4.  hdr = &buffer[slot * record_size]
5.  memcpy user_data into hdr + sizeof(RecordHeader)
6.  next_counter = (next_counter + 1) & 0xFF
7.  hdr->record_counter = next_counter
8.  hdr->tx_timestamp_ns = clock_gettime(CLOCK_MONOTONIC_RAW)
9.  meta_->next_counter = next_counter;   // persist BEFORE the release fence
10. std::atomic_thread_fence(memory_order_release)
11. write_index.store(write_index + 1, memory_order_release)
```

### 5.5 Read Protocol (Receiver of a given interface)

```
1.  Load write_index  (memory_order_acquire)
2.  IF write_index == read_index:
        return Error::BufferEmpty  // or spin-wait in blocking mode
3.  slot = read_index % max_records
4.  hdr = &buffer[slot * record_size]
5.  expected_counter = (expected_counter + 1) & 0xFF
6.  IF hdr->record_counter != expected_counter:
        return Error::CounterMismatch  // integrity failure
7.  memcpy user_data from hdr + sizeof(RecordHeader)
8.  timestamp_ns = hdr->tx_timestamp_ns
9.  read_index.store(read_index + 1, memory_order_release)
10. return {data, timestamp, Ok}
```

### 5.6 Blocking vs Non-Blocking

The API provides both modes:

- `try_push()` / `try_pop()` — return immediately with an `Error` code
- `push()` / `pop()` — spin-wait (with `std::this_thread::yield()` backoff) until the operation succeeds. Both return `Error` to allow reporting unrecoverable errors (e.g., `CounterMismatch`). Suitable when processes are in a tight loop; not suitable for general-purpose blocking (which would require a futex/eventfd, adding dependencies we want to avoid).

### 5.7 Why `ready_flag` Is Unnecessary (Formal Justification)

In a correct SPSC ring buffer with monotonic indices:

1. The sender writes data, then issues a **release fence** followed by a **release-store** of `write_index`.
2. The receiver **acquire-loads** `write_index`. The release-acquire pair guarantees that all stores sequenced-before the sender's release fence are visible to the receiver.
3. Therefore, when the receiver sees `write_index > read_index`, the data in slot `read_index % max_records` is **already fully written and visible**.

A per-slot `ready_flag` adds no additional happens-before relationship:
- The sender sequence is: write data → fence → `ready_flag.store(1, release)` → `write_index.store(..., release)`.
- The receiver sees `write_index` advanced (acquire), which already guarantees visibility of all prior stores (including `ready_flag`).
- The `ready_flag.store(0, release)` before writing data provides no useful synchronization — it only creates a window where the receiver can spuriously see `ready_flag == 0` even though `write_index` has been advanced (sender preempted between the two stores).

**Result:** Removing `ready_flag` eliminates `Error::NotReady`, reduces per-slot memory, and removes two atomic operations per write (one fence already covers all needed ordering).

### 5.8 Memory Ordering Summary

| Operation | Ordering | Purpose |
|-----------|----------|---------|
| Sender reads `read_index` | acquire | See all prior receiver completions |
| Sender writes user data | (none) | Visibility ensured by subsequent fence |
| Sender writes `meta_->next_counter` | (none) | Persisted before fence; ordered by release fence |
| `atomic_thread_fence` | release | Ensure all previous stores are visible before `write_index` update |
| Sender writes `write_index++` | release | Reader must see new index and all data written before the fence |
| Receiver reads `write_index` | acquire | See latest sender write and all data |
| Receiver writes `read_index++` | release | Sender must see consumed slot |
| Creator writes `ShmHeader.initialized=1` | release | Opener must see all descriptors and metadata |
| Opener reads `ShmHeader.initialized` | acquire | Wait until all layout data is written |

---

## 6. Data Structure Designs

### 6.1 C++ Core Types (in `include/lpipe/`)

```cpp
// error.hpp
namespace lpipe {
enum class Error : int32_t {
    Ok              =  0,
    BufferFull      = -1,
    BufferEmpty     = -2,
    CounterMismatch = -4,
    ShmCreateFailed = -10,
    ShmOpenFailed   = -11,
    ShmTruncFailed  = -12,
    ShmMapFailed    = -13,
    ShmLockFailed   = -14,   // fcntl lock failure (another sender exists for this interface)
    InvalidArg      = -20,
    InvalidLayout   = -21,
    LayoutMismatch  = -22,   // InterfaceDesc mismatch between endpoints
};
}
```

```cpp
// common.hpp
namespace lpipe {

static constexpr uint32_t LPIPE_MAGIC      = 0x4C504950;  // "LPIP"
static constexpr uint32_t LPIPE_VERSION    = 1;
static constexpr uint32_t LPIPE_MAX_INTERFACES = 64;
static constexpr uint64_t LPIPE_MAX_BYTES_ATTR  = 65536;  // 64 KiB max for 'bytes' type
static constexpr uint32_t LPIPE_MAX_INTERFACE_NAME = 63;  // leave room for null terminator

enum class Role : uint8_t {
    Sender   = 0,
    Receiver = 1,
};

struct alignas(64) ShmHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t interface_count;
    std::atomic<uint32_t> initialized; // 0=creating, 1=ready (release-store after all descriptors written)
    uint64_t total_size;
    uint32_t creator_pid;         // PID of process that created the shm (sender of first interface)
    uint8_t  _reserved[32];
};
static_assert(sizeof(ShmHeader) == 64);

struct InterfaceDesc {
    char     name[64];
    uint32_t max_records;
    uint32_t record_size;       // sizeof(RecordHeader) + sizeof(UserStruct) padded
    uint64_t buffer_offset;     // byte offset from shm base to slot 0
    uint64_t meta_offset;       // byte offset from shm base to InterfaceMeta
    uint8_t  _reserved[40];
};
static_assert(sizeof(InterfaceDesc) == 128);

struct RecordHeader {
    uint8_t   record_counter;
    uint8_t   _reserved[7];
    uint64_t  tx_timestamp_ns;
};
static_assert(sizeof(RecordHeader) == 16);

struct alignas(64) InterfaceMeta {
    std::atomic<uint32_t> write_index;
    std::atomic<uint32_t> read_index;
    std::atomic<uint64_t> session_id;   // per-interface: acquire/release access for sender restart detection
    std::atomic<uint32_t> sender_pid;   // PID of the sender process for THIS interface (0 = none); atomic for safe cross-process read
    uint8_t               next_counter; // persisted on every push (best-effort, not authoritative across sessions)
    uint8_t               _padding[43];
};
static_assert(sizeof(InterfaceMeta) == 64);

// Description of an interface known at compile-time (from generated code)
struct InterfaceDef {
    const char* name;
    uint32_t    max_records;
    uint32_t    record_size;
    uint32_t    record_align;
};

// Per-interface configuration passed to Endpoint constructor
struct InterfaceConfig {
    InterfaceDef def;
    Role         role;
};

// Lock-free assertions — build must fail if atomics are not lock-free
static_assert(std::atomic<uint32_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint32_t>");
static_assert(std::atomic<uint64_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint64_t> (session_id on 64-bit platforms)");
static_assert(std::atomic<uint8_t>::is_always_lock_free,
    "lpipe requires lock-free std::atomic<uint8_t>");

} // namespace lpipe
```

### 6.2 Endpoint Class (replaces Sender/Receiver)

```cpp
// endpoint.hpp
namespace lpipe {

class Endpoint {
public:
    // configs: array of InterfaceConfig, one per interface
    // count: number of interfaces
    // shm_name: shared-memory name (e.g., "/lpipe_myapp")
    //
    // If this Endpoint's role for configs[0] is Sender:
    //   Creates or resumes the shared memory region (ShmRegion::CreateOrOpen).
    //   Writes ShmHeader, InterfaceDesc entries, initializes InterfaceMeta.
    //   For each interface where role == Sender: initializes write side.
    //   For each interface where role == Receiver: initializes read side.
    // If this Endpoint's role for configs[0] is Receiver:
    //   Opens existing shared memory (ShmRegion::OpenOnly).
    //   Validates layout against configs.
    //   For each interface where role == Sender: acquires byte-range fcntl lock,
    //     writes sender_pid, increments session_id, initializes write side.
    //   For each interface where role == Receiver: initializes read side,
    //     tracks session_id for sender restart detection.
    Endpoint(const InterfaceConfig* configs, uint32_t count,
             const char* shm_name);

    ~Endpoint();

    // Write a record to interface #index.
    // Only valid if configs[index].role == Role::Sender.
    // Bounds-checked: throws std::out_of_range if index >= count_.
    template<typename T>
    Error write(uint32_t index, const T& data);

    // Read a record from interface #index.
    // Only valid if configs[index].role == Role::Receiver.
    // Bounds-checked: throws std::out_of_range if index >= count_.
    template<typename T>
    Error read(uint32_t index, T& data,
               uint64_t* out_timestamp_ns = nullptr,
               uint8_t*  out_counter = nullptr);

    // Query the role of this Endpoint for a given interface.
    Role     role(uint32_t index) const;
    uint32_t count() const noexcept;
    const ShmHeader* header() const;

private:
    struct InterfaceState {
        uint8_t*        buffer_base;
        InterfaceMeta*  meta;
        uint32_t        max_records;
        uint32_t        record_size;
        Role            role;
        uint8_t         next_counter;           // meaningful when role == Sender
        uint8_t         expected_counter;       // meaningful when role == Receiver
        uint64_t        last_seen_session_id;   // for receiver roles: detect sender restart
    };

    ShmRegion                    shm_;
    std::vector<InterfaceState>  interfaces_;
    uint32_t                     count_;
};

} // namespace lpipe
```

**Template bodies:** `Endpoint::write<T>` and `Endpoint::read<T>` are template methods. Their implementation bodies are placed directly in `endpoint.hpp` (after the class declaration). Non-template helper code (constructor, destructor, `role()`, `count()`) resides in `src/endpoint.cpp`.

### 6.3 Python Data Models (in `scripts/schema.py`)

```python
# Internal representation of a JSON interface
@dataclass
class Attribute:
    name: str
    type: str    # one of: uint8, uint32, int32, float32, bytes
    size: int    # for 'bytes' type only; 0 for fixed-size types

@dataclass
class Interface:
    name: str
    max_records: int
    attributes: list[Attribute]

@dataclass
class Config:
    version: str
    interfaces: list[Interface]
```

---

## 7. Circular Buffer Design

### 7.1 Typed Circular Buffer (`TypedCircularBuffer<T>`)

A header-only template class that maps directly onto a slice of shared memory. **Counter state is not stored as a member** — it is passed by reference from the owning `Endpoint`, making `TypedCircularBuffer` safe to create on demand, return by value, or copy. Each interface's buffer is independently managed — different interfaces have their own `InterfaceMeta`, their own counter state, and their own sender/receiver roles.

```cpp
template<typename T>
class TypedCircularBuffer {
public:
    TypedCircularBuffer(void* buffer_base,     // start of slot 0
                        InterfaceMeta* meta,    // write/read indices
                        uint32_t max_records,
                        uint32_t record_size);

    [[nodiscard]] Error try_push(const T& data, uint8_t& next_counter);
    [[nodiscard]] Error try_pop(T& data,
                                uint8_t& expected_counter,
                                uint64_t* out_timestamp_ns = nullptr,
                                uint8_t*  out_counter = nullptr);

    [[nodiscard]] Error push(const T& data, uint8_t& next_counter);
    [[nodiscard]] Error pop(T& data, uint8_t& expected_counter);

    [[nodiscard]] uint32_t available() const noexcept;
    [[nodiscard]] uint32_t free_slots() const noexcept;
    [[nodiscard]] bool     empty()      const noexcept;
    [[nodiscard]] bool     full()       const noexcept;

private:
    uint8_t*        buffer_base_;
    InterfaceMeta*  meta_;
    uint32_t        max_records_;
    uint32_t        record_size_;
};
```

### 7.2 Counter State Ownership

| State Variable | Owner | Initial Value | Shared-Memory Backup |
|---------------|-------|---------------|---------------------|
| `next_counter` (per interface) | `Endpoint` — for interfaces where role == Sender | `0` (fresh create or restart) | `InterfaceMeta.next_counter` — written by sender on every `try_push` (best-effort, not authoritative across sessions) |
| `expected_counter` (per interface) | `Endpoint` — for interfaces where role == Receiver | `0` (fresh open or session change) | None (receiver-local only) |
| `session_id` (per interface) | `Endpoint` (sender role increments; receiver role reads) | `1` on first sender start; incremented on each restart | `InterfaceMeta.session_id` |
| `sender_pid` (per interface) | `Endpoint` (sender role writes) | Written on sender claim | `InterfaceMeta.sender_pid` |

**Counter invariant:** The sender increments `next_counter` modulo 256 before writing each record, so the first record written has `record_counter = 1`. The receiver initializes `expected_counter` to **0**. The read protocol increments `expected_counter` first (0→1), then compares against the record counter (1), so the first comparison matches. After each successful `try_pop`, `expected_counter` holds the counter of the last-read record, and the next increment produces the expected counter for the next record.

### 7.3 Crash Recovery Protocol

When a sender process for a given interface restarts after a crash:

1. **Sender** (the Endpoint with Sender role on this interface):
   - If this Endpoint is the shm creator (sender of first interface), uses `ShmRegion::Mode::CreateOrOpen`.
   - If the segment **already exists** (prior crash), the sender **does not zero** the region. Instead:
     - Waits for the `ShmHeader.initialized` flag to be 1 (must already be set from prior creation).
     - Validates `ShmHeader` (magic, version, interface_count).
     - Validates `InterfaceDesc` entries against its local config (same as opener path — see m4 fix).
     - For the interface it's claiming sender role on: acquires the byte-range fcntl lock for that interface's `InterfaceMeta`.
     - **Resets the counter sequence**: sets its local `next_counter = 0` (so the first new record will have `record_counter = 1`).
     - Writes `meta->next_counter = 0` to shared memory.
     - Increments `InterfaceMeta.session_id` (atomic release-store).
     - Writes its PID to `InterfaceMeta.sender_pid` (atomic release-store).
     - Unread records from the previous session remain intact in the buffer, but the counter sequence starts fresh.

2. **Receiver** (the Endpoint with Receiver role on this interface) detects the new `session_id` on its next read cycle for that interface:
   - Loads `InterfaceMeta.session_id` with `memory_order_acquire`.
   - If it differs from `last_seen_session_id`:
     - Sets `expected_counter = 0` for that interface.
     - Updates `last_seen_session_id = current_session_id`.
   - The next `try_pop` increments `expected_counter` from 0 to 1, matching the first record of the new session (`record_counter = 1`).

3. **Unread records from old session**: If the receiver has not yet consumed all records written by the old sender session before detecting the `session_id` change, those remaining old-session records will carry counters from the old sequence. Since `expected_counter` has been reset, reading old-session records after a session change will produce `CounterMismatch`. **In the normal crash-recovery flow, the receiver drains all available records (until `BufferEmpty`) before the new sender is restarted**, avoiding this scenario. If the race occurs, the `CounterMismatch` on old-session records correctly signals a session boundary to the application.

4. **`next_counter` persistence**: `InterfaceMeta.next_counter` is updated on every `try_push` with the sender's current counter value. It is written **before** the release fence (see §5.4), so if `write_index` is advanced, `next_counter` is guaranteed to be persisted. It serves as a best-effort marker of the last written record's counter and is not used as the authoritative counter seed across actual crash-restart cycles (since the counter sequence is reset to 1 on each new session).

**Key property**: Different interfaces can have their senders crash and restart independently. The crash of one interface's sender does not affect the data flow or counter tracking on other interfaces. The per-interface `session_id` enables this isolation, and each interface's counter sequence resets independently on its sender's restart.

### 7.4 Overflow / Underflow Handling

| Condition | Detection | Action |
|-----------|-----------|--------|
| Buffer full | `write_index - read_index == max_records` | `try_push` returns `Error::BufferFull`; `push()` spin-waits |
| Buffer empty | `write_index == read_index` | `try_pop` returns `Error::BufferEmpty`; `pop()` spin-waits |
| Counter mismatch | `hdr->record_counter != expected_counter` | Return `Error::CounterMismatch` (indicates lost or corrupted records) |

---

## 8. JSON Schema Design

### 8.1 File Format

```json
{
  "version": "1",
  "interfaces": [
    {
      "name": "vehicle_state",
      "max_records": 64,
      "attributes": [
        { "name": "speed_mps",  "type": "float32" },
        { "name": "gear",       "type": "uint8"   },
        { "name": "rpm",        "type": "uint32"  },
        { "name": "flags",      "type": "uint8"   }
      ]
    },
    {
      "name": "diagnostics",
      "max_records": 128,
      "attributes": [
        { "name": "error_code", "type": "uint32"           },
        { "name": "severity",   "type": "uint8"            },
        { "name": "message",    "type": "bytes", "size": 512 }
      ]
    }
  ]
}
```

### 8.2 Validation Rules

| Rule | Check | Error Message |
|------|-------|---------------|
| Top-level is a JSON object | `isinstance(data, dict)` | "Config must be a JSON object" |
| `version` is `"1"` | `data["version"] == "1"` | "Unsupported config version" |
| `interfaces` is a non-empty array | `isinstance(arr, list) and len(arr) > 0` | "interfaces must be a non-empty array" |
| Interface name is non-empty, ≤ 63 chars, valid C identifier | `0 < len(name) <= 63 and name.isidentifier()` | "Interface name must be a valid identifier (1-63 chars)" |
| Interface name is unique | `len(names) == len(set(names))` | "Duplicate interface name: X" |
| `max_records` is positive integer ≤ 65536 | `1 <= max_records <= 65536` | "max_records must be in [1, 65536]" |
| `attributes` is non-empty array | `len(attrs) > 0` | "Interface X has an empty attribute list" |
| Attribute name is non-empty, valid C identifier | Checks | "Invalid attribute name: X" |
| Attribute name is unique within interface | Checks | "Duplicate attribute name: X" |
| `type` is one of: `uint8`, `uint32`, `int32`, `float32`, `bytes` | Whitelist | "Unsupported type: X" |
| For `bytes` type, `size` must be present, integer, in [1, 65536] | `isinstance(size, int) and 1 <= size <= 65536` | "bytes attribute X requires size in [1, 65536]" |
| Total record count across all interfaces does not exceed implementation limit | `sum(max_records) <= 2^31` | "Too many total records" |
| `kTotalShmSize` fits in uint64_t and ≤ 1 GiB | Computed | "Total shared memory size exceeds implementation limit" |

### 8.3 Type Mapping

| JSON `type` | C++ Type | `sizeof` | Notes |
|-------------|----------|----------|-------|
| `uint8` | `uint8_t` | 1 | |
| `uint32` | `uint32_t` | 4 | |
| `int32` | `int32_t` | 4 | |
| `float32` | `float` | 4 | |
| `bytes` | `uint8_t arr[N]` | N | `N` comes from `size` field; max 65536 |

---

## 9. Code Generation Design

### 9.1 Generator Pipeline

```
config/interfaces.json
        │
        ▼
  ┌─────────────┐
  │ schema.py    │  validates JSON → produces validated Config object
  └──────┬───────┘
         │
         ▼
  ┌─────────────┐
  │ lpipe_gen.py │  reads Config → emits C++ headers
  └──────┬───────┘
         │
         ▼
  generated/
    ├── lpipe_gen_all.hpp            (umbrella include)
    ├── lpipe_gen_<name>.hpp         (per interface)
    └── lpipe_gen_layout.hpp         (shared memory size + descriptor table + offsets)
```

### 9.2 Generated File — Per Interface (`lpipe_gen_<name>.hpp`)

```cpp
#pragma once
#include <cstdint>
#include <cstddef>
#include <type_traits>
#include "lpipe/common.hpp"
#include "lpipe/circular_buffer.hpp"

namespace lpipe_gen {

struct vehicle_state {
    float    speed_mps;
    uint8_t  gear;
    uint32_t rpm;
    uint8_t  flags;
};
static_assert(std::is_standard_layout_v<vehicle_state>);
static_assert(std::is_trivially_copyable_v<vehicle_state>);
static_assert(sizeof(vehicle_state) == 12,
    "sizeof(vehicle_state) mismatch between Python generator and C++ compiler. "
    "Rebuild generated headers.");

constexpr lpipe::InterfaceDef kInterfaceDef_vehicle_state = {
    "vehicle_state",
    64,
    sizeof(lpipe::RecordHeader) + sizeof(vehicle_state),
    static_cast<uint32_t>(alignof(vehicle_state))
};

using vehicle_state_Buffer = lpipe::TypedCircularBuffer<vehicle_state>;

} // namespace lpipe_gen
```

### 9.3 Generated File — Layout (`lpipe_gen_layout.hpp`)

```cpp
#pragma once
#include "lpipe/common.hpp"
#include "lpipe_gen_vehicle_state.hpp"
// ... other per-interface includes ...

namespace lpipe_gen {

constexpr uint32_t kInterfaceCount = 2;

constexpr lpipe::InterfaceDef kAllInterfaceDefs[kInterfaceCount] = {
    kInterfaceDef_vehicle_state,
    kInterfaceDef_diagnostics,
};

// Total shared memory size (computed at generation time by Python)
constexpr uint64_t kTotalShmSize = /* computed from descriptors */;

// Per-interface offset constants (computed at generation time by Python)
constexpr uint64_t kOffset_vehicle_state_buffer = /* ... */;
constexpr uint64_t kOffset_vehicle_state_meta   = /* ... */;
constexpr uint64_t kOffset_diagnostics_buffer   = /* ... */;
constexpr uint64_t kOffset_diagnostics_meta     = /* ... */;

} // namespace lpipe_gen
```

**Design note:** `kTotalShmSize` and per-interface buffer/meta offsets are computed once by the Python generator and emitted as constants. The `Endpoint` uses these constants directly rather than recomputing them in C++, eliminating the risk of layout divergence. A `static_assert` in `Endpoint` verifies that `kTotalShmSize` matches the `ShmRegion` size.

### 9.4 Template Approach

The Python generator uses `string.Template` (from the standard library) for each file type:

```
templates/
  interface_hpp.tmpl     →  lpipe_gen_<name>.hpp
  layout_hpp.tmpl        →  lpipe_gen_layout.hpp
  all_hpp.tmpl           →  lpipe_gen_all.hpp
```

No Jinja2 — the templates are simple enough for `string.Template` or `str.format()`. Each template file contains placeholders like `${struct_name}`, `${attributes}`, `${interface_name}`, `${python_size}`, etc.

### 9.5 C++ Type Name Mapping (Python Utility)

```python
CPP_TYPE_MAP = {
    "uint8":   "uint8_t",
    "uint32":  "uint32_t",
    "int32":   "int32_t",
    "float32": "float",
    "bytes":   "uint8_t",   # becomes array
}

SIZEOF_MAP = {
    "uint8": 1, "uint32": 4, "int32": 4, "float32": 4
}
```

---

## 10. CMake Build System Design

### 10.1 Top-Level `CMakeLists.txt`

```cmake
cmake_minimum_required(VERSION 3.25)
project(lpipe VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- Compiler flags ---
add_compile_options(-Wall -Wextra -Wpedantic)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-O3 -DNDEBUG -march=native)
endif()

# --- Core library ---
add_subdirectory(src)

# --- Code generation (invoke Python) ---
add_custom_target(generate_lpipe ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/generated
    COMMAND python3 ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
            ${CMAKE_SOURCE_DIR}/config/example_interfaces.json
            ${CMAKE_BINARY_DIR}/generated
    COMMENT "Generating lpipe interface headers..."
    DEPENDS ${CMAKE_SOURCE_DIR}/config/example_interfaces.json
            ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
            ${CMAKE_SOURCE_DIR}/scripts/schema.py
            ${CMAKE_SOURCE_DIR}/templates/interface_hpp.tmpl
            ${CMAKE_SOURCE_DIR}/templates/layout_hpp.tmpl
            ${CMAKE_SOURCE_DIR}/templates/all_hpp.tmpl
)

# --- Executables ---
add_subdirectory(examples)

# --- Tests ---
enable_testing()
add_subdirectory(tests)

# --- Benchmarks ---
option(LPIPE_BUILD_BENCHMARKS "Build benchmarks" OFF)
if(LPIPE_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
```

### 10.2 `src/CMakeLists.txt`

```cmake
add_library(lpipe_core STATIC
    shm.cpp
    endpoint.cpp
)
target_include_directories(lpipe_core PUBLIC
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_BINARY_DIR}/generated
)
add_dependencies(lpipe_core generate_lpipe)

# Conditionally link librt — only needed on older glibc (<2.17)
include(CheckLibraryExists)
check_library_exists(rt shm_open "" HAVE_RT)
if(HAVE_RT)
    target_link_libraries(lpipe_core PUBLIC rt)
endif()
```

### 10.3 `tests/CMakeLists.txt`

Each test is a standalone executable linked against `lpipe_core`:

```cmake
function(add_lpipe_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE lpipe_core)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

add_lpipe_test(test_circular_buffer)
add_lpipe_test(test_shm)
add_lpipe_test(test_integration)
add_lpipe_test(test_generated)
```

`test_integration` spawns a child process via `fork()` with a timeout to validate end-to-end communication with per-interface roles.

---

## 11. Error Handling Strategy

### 11.1 C++ Side

| Level | Mechanism | Example |
|-------|-----------|---------|
| Constructor / initialization | Exceptions (`std::runtime_error`, `std::invalid_argument`) | `ShmRegion` throws if `shm_open` fails or `fcntl` lock cannot be acquired |
| Endpoint startup — duplicate sender | Exception (`std::runtime_error`) | `ShmLockFailed` if another process holds the byte-range fcntl lock for this interface |
| Runtime write/read | `lpipe::Error` return code | `try_push()` returns `Error::BufferFull` |
| Blocking `pop()` | `lpipe::Error` return code | Returns `Error::CounterMismatch` on unrecoverable integrity failure; does not spin forever |
| Endpoint layout validation | Exception (`std::runtime_error`) | `LayoutMismatch` if InterfaceDesc differs from compile-time definition |
| Fatal (assertion-like) | `std::terminate` / `static_assert` | Detecting non-lock-free atomics at compile time |
| Destructor | No-throw guarantee; errors logged to stderr | `shm_unlink` failure is non-fatal |

### 11.2 Python Side

- Validation errors: print `ERROR: <message>` to stderr, `sys.exit(1)`
- Generation errors: print `ERROR: <message>` to stderr, `sys.exit(1)`
- Warnings: print `WARNING: <message>` to stderr, continue

### 11.3 Logging

The library does **not** include a logging framework (to stay zero-dependency). Debug output goes to `stderr` via `fprintf` and is guarded by `#ifndef NDEBUG` or a compile-time `LPIPE_DEBUG` macro.

---

## 12. Signal Safety

### 12.1 Overview

The lpipe data structures are designed to be safe under signal delivery (SIGINT, SIGTERM, SIGSEGV, etc.). The key invariants:

1. **write()**: The sender writes user data, issues a release fence, then advances `write_index`. If a signal (or crash) occurs between the data write and the `write_index` advance, the slot remains in a "written but unrevealed" state — the receiver will never see it. This is safe.

2. **read()**: The receiver loads `write_index` with acquire, which guarantees visibility of all prior sender stores. The counter check happens before `memcpy` of user data. If a signal occurs during `memcpy`, partial data may be visible on retry but will be detected by the counter check (which happens before the copy).

3. **next_counter persistence**: `InterfaceMeta.next_counter` is stored to shared memory BEFORE the release fence. If a signal occurs after the fence but before the next instruction, `write_index` has been advanced but `next_counter` may not yet reflect the latest counter. On the next `write()`, `next_counter` is restored from the local counter state (passed by reference from `Endpoint`), not from shared memory.

4. **File descriptor cleanup**: On process termination, the kernel closes all open file descriptors, which automatically releases all fcntl byte-range locks held by that process. This allows a new sender to acquire the lock.

### 12.2 Recommendation

Install signal handlers that set a global `volatile sig_atomic_t` flag rather than calling `_exit()` or `longjmp()` from the handler. The `Endpoint` destructor handles `shm_unlink`. If your process must terminate immediately in a signal handler, calling `_exit()` is safe — the kernel cleans up fds and locks.

### 12.3 `ready_flag` Removal

The prior `ready_flag` per-slot flag has been removed (see §5.7 for the formal justification). This eliminates one class of mid-write corruption where a signal could arrive between `ready_flag.store(1, release)` and `write_index.store(..., release)`, causing the receiver to see `ready_flag == 0` even though `write_index` has been advanced.

## 13. Compile-Time Options

### 13.1 `LPIPE_NO_FCNTL_LOCK`

On NFS or certain filesystems, `fcntl` byte-range locks on shared-memory file descriptors may not work correctly (ENOSYS, EOPNOTSUPP, or other errors). Define `LPIPE_NO_FCNTL_LOCK` at compile time to disable the fcntl lock acquisition in `Endpoint`:

```cpp
// In endpoint.cpp, the fcntl lock acquisition is guarded:
#ifndef LPIPE_NO_FCNTL_LOCK
    if (!shm_.acquire_byte_range_lock(meta_off, sizeof(InterfaceMeta))) {
        throw std::runtime_error("ShmLockFailed: ...");
    }
#endif
```

Usage:
```bash
cmake .. -DCMAKE_CXX_FLAGS="-DLPIPE_NO_FCNTL_LOCK"
```

**Caveats**:
- Disables per-interface sender exclusivity enforcement. Two processes could simultaneously claim sender for the same interface, leading to data corruption.
- Use only in single-process testing or environments where fcntl locks on shm fds are known not to work.

### 13.2 Other Compile-Time Checks

| Check | Location | Description |
|-------|----------|-------------|
| Lock-free atomics | `common.hpp` | `static_assert` that `atomic<uint32_t>`, `atomic<uint64_t>`, `atomic<uint8_t>` are lock-free |
| Alignment | `common.hpp` | `alignas(64)` on `ShmHeader` and `InterfaceMeta`; `static_assert` on `sizeof` |
| Size overflow | `lpipe_gen.py` and `endpoint.cpp` | Total SHM size verified ≤ 1 GiB and fits in `uint64_t` |
| Name length | `shm.cpp` | Validated in `ShmRegion` constructor |
| Struct sizes | Generated headers | `static_assert` that `sizeof(UserStruct)` matches Python expectation |

## 14. Benchmarks

### 14.1 Latency Benchmark (`benchmarks/bench_latency.cpp`)

Single-process benchmark using shared memory with `MAP_SHARED | MAP_ANONYMOUS`. Two threads (writer + reader) interact through a `TypedCircularBuffer`. Measures the time for one `push` + one `pop` over 1,000,000 iterations, computing min/median/p99/max latency.

Tests three record sizes:
- Small: 16 bytes (8B writer timestamp + 8B payload)
- Medium: 64 bytes
- Large: 4 KiB

### 14.2 Throughput Benchmark (`benchmarks/bench_throughput.cpp`)

Two-process benchmark using `fork()` and the `Endpoint` API with per-interface roles. Process A writes on its sender interfaces while Process B writes on its sender interfaces (bidirectional). Measures records/second over a 5-second window for multiple buffer sizes (64, 256, 1024, 4096 slots).

### 14.3 Building Benchmarks

```bash
cmake .. -DCMAKE_BUILD_TYPE=Release -DLPIPE_BUILD_BENCHMARKS=ON
make
./benchmarks/bench_latency
./benchmarks/bench_throughput
```

## 15. Cleanup Utilities

### 15.1 `tools/lpipe_cleanup.cpp`

A standalone utility that scans `/dev/shm/` for files matching `lpipe_*` and removes them via `shm_unlink`. Supports dry-run mode (default) and `--force` mode for actual removal.

Build:
```bash
g++ -std=c++17 -o lpipe_cleanup tools/lpipe_cleanup.cpp -lrt
```

### 15.2 Manual Cleanup

```bash
rm /dev/shm/lpipe_*
```

### 15.3 Programmatic Cleanup

Use `ShmRegion::Mode::Recreate` to create or truncate a shared memory segment (zero-initializes it):

```cpp
ShmRegion shm(name, size, ShmRegion::Mode::Recreate);
```

## 16. Thread Safety Considerations

| Scenario | Guarantee | Rationale |
|----------|-----------|-----------|
| One sender thread, one receiver thread per interface | Full thread safety — lock-free SPSC | Core design |
| Multiple sender threads in same process on same interface | **Not safe by default** — user must serialize writes | SPSC semantics |
| Multiple receiver threads in same process on same interface | **Not safe by default** — user must serialize reads | SPSC semantics |
| Process A is sender for itf0, Process B is receiver for itf0 | Safe — atomic operations across processes via `MAP_SHARED` | POSIX shared memory + lock-free atomics guarantee |
| Process A is sender for itf0 & itf2 AND receiver for itf1 | Safe — each interface has independent metadata, independent `session_id`, independent counter state | No shared mutable state between interfaces |
| Multiple threads in same Endpoint writing to different interfaces | Safe — each interface has independent metadata and independent counter state | No contention between interfaces |
| `Endpoint` construction/destruction | Not thread-safe between construction and use; all other threads must have `happens-before` relationship | RAII lifecycle is single-threaded by design |
| Two sender processes on same interface | **Detected and prevented** via byte-range `fcntl(F_SETLK)` advisory lock on the interface's `InterfaceMeta` region | Lock acquired when claiming sender role; auto-released on fd close |

---

## 17. Directory Tree

```
lpipe/
├── CMakeLists.txt                    # Top-level CMake
├── LICENSE                           # MIT
├── README.md                         # Project overview & build instructions
├── architecture.md                   # This document
├── implementation-plan.md            # Iteration roadmap
├── ideas.md                          # Original concept notes
├── .gitignore
│
├── config/
│   └── example_interfaces.json       # Example JSON configuration
│
├── include/
│   └── lpipe/
│       ├── common.hpp                # ShmHeader, InterfaceDesc, RecordHeader, InterfaceMeta, InterfaceDef, InterfaceConfig, Role enum; lock-free assertions
│       ├── error.hpp                 # Error enum
│       ├── circular_buffer.hpp       # TypedCircularBuffer<T> (header-only, counter-by-ref)
│       ├── shm.hpp                   # ShmRegion RAII class (stores name_)
│       └── endpoint.hpp              # Endpoint class (owns per-interface counter arrays for both roles)
│
├── src/
│   ├── CMakeLists.txt
│   ├── shm.cpp                       # ShmRegion implementation (O_CLOEXEC, fcntl lock)
│   └── endpoint.cpp                  # Endpoint implementation
│
├── scripts/
│   ├── schema.py                     # JSON validation logic & data models
│   ├── lpipe_gen.py                  # Code generator entry point (emits size guards, offsets)
│   └── test_validation.py            # Unit tests for schema.py (run via pytest or unittest)
│
├── templates/
│   ├── interface_hpp.tmpl            # Template for per-interface header
│   ├── layout_hpp.tmpl               # Template for layout header (with offset constants)
│   └── all_hpp.tmpl                  # Template for umbrella include
│
├── examples/
│   ├── CMakeLists.txt
│   ├── endpoint_A_example.cpp        # Example: Endpoint A (sender of itf0, receiver of itf1)
│   └── endpoint_B_example.cpp        # Example: Endpoint B (receiver of itf0, sender of itf1)
│
├── tests/
│   ├── CMakeLists.txt
│   ├── test_circular_buffer.cpp      # Unit tests for TypedCircularBuffer
│   ├── test_shm.cpp                  # Unit tests for ShmRegion (including byte-range fcntl locks)
│   └── test_integration.cpp          # End-to-end test (fork-based, with timeout, per-interface roles)
│
└── benchmarks/
    ├── CMakeLists.txt
    ├── bench_latency.cpp             # Single-process latency benchmark
    └── bench_throughput.cpp          # Two-process throughput benchmark
```

**Note:** `tests/test_sync.cpp` has been removed from the directory tree. All SPSC protocol correctness tests are covered by `tests/test_circular_buffer.cpp`. `sender.hpp`/`sender.cpp` and `receiver.hpp`/`receiver.cpp` have been **replaced** by `endpoint.hpp`/`endpoint.cpp`.

---

## 18. Technology Stack Summary

| Layer | Technology | Version |
|-------|-----------|---------|
| Language | C++ | 17 |
| Compiler | GCC | 13+ (tested) |
| Build System | CMake | 3.25+ |
| Scripting | Python | 3.10+ |
| IPC Mechanism | POSIX shared memory (`shm_open`, `mmap`) | — |
| Synchronization | `std::atomic` with explicit memory orders | C++17 |
| Per-Interface Sender Enforcement | `fcntl(F_SETLK)` byte-range advisory lock per interface | POSIX.1-2001 |
| Time Source | `clock_gettime(CLOCK_MONOTONIC_RAW)` | POSIX.1-2008 |
| External Dependencies | **None** | — |

---

## 19. Assumptions & Open Questions

1. **Assumption**: One sender and one receiver per interface. A process can be both a sender (on some interfaces) and a receiver (on others). Multi-reader or multi-writer per interface is out of scope. Single-sender per interface is enforced via per-interface byte-range `fcntl` advisory lock.
2. **Assumption**: The shared-memory name (`/lpipe_<name>`) is known out-of-band or hardcoded. Name length must not exceed `NAME_MAX` (255 on Linux).
3. **Assumption**: `std::atomic<uint32_t>` and `std::atomic<uint8_t>` are lock-free on the target architecture (x86-64, ARMv8). This is **asserted at compile time** via `static_assert(is_always_lock_free)`. If the assertion fails, the build aborts with a clear error message.
4. **Assumption**: The process that is the sender of the **first interface** (interface index 0) creates the shared-memory region first. The other process opens it afterward. A startup race where the opener tries to open before the creator finishes is handled by `Mode::OpenOnly` retrying with exponential backoff.
5. **Assumption**: Processes are co-located on the same machine (LOCAL IPC). Network transport is out of scope.
6. **Open**: Should `push()`/`pop()` (blocking variants) support a timeout? → Deferred to a later iteration; initial implementation uses unbounded spin-wait with yield.
7. **Open**: Should we support dynamically adding/removing interfaces at runtime? → No; all interfaces are defined statically at compile time via the JSON config.
8. **Assumption**: After a sender crash for a given interface, the user restarts exactly one sender process for that interface. Multiple simultaneous restarts are prevented by the per-interface fcrtl byte-range lock.
9. **Assumption**: `fcntl(F_SETLK)` on a shared-memory file descriptor works on the target Linux kernel. This is true for Linux 2.6+ with tmpfs. Byte-range locks on shm fds follow the same semantics as regular file descriptor locks.
10. **Assumption**: Interface index 0 is always present. The process that is the sender of interface 0 is responsible for creating and initializing the shared memory. Both processes agree on interface ordering (same `InterfaceConfig` array in the same order).

---

## 20. Design Changes from Reviews (Traceability)

The following table maps review findings to the design changes made in this revision:

| Finding | Severity | Change |
|---------|----------|--------|
| F#1 Counter init mismatch | Critical | Receiver `expected_counter_` initialized to **0** (not 1) so the increment-then-compare read protocol produces 1 on first pop, matching first record's counter 1. §7.2 |
| F#2 Per-object counter state | Critical | Counter state moved from `TypedCircularBuffer` members to `Endpoint` per-interface arrays; passed by reference to `try_push`/`try_pop` (§7.1) |
| F#3 `atomic<uint8_t>` not lock-free | Critical | `static_assert(is_always_lock_free)` added in `common.hpp` (§6.1); `ready_flag` (the uint8_t atomic) removed entirely (§5.7) |
| F#4 Sender restart destroys data | Critical | `CreateOrOpen` mode detects existing segment and resumes without zeroing (§7.3); per-interface `session_id` enables receiver detection |
| F#5 No role enforcement | Critical | Per-interface `sender_pid` + byte-range `fcntl` locks enforce single-sender per interface (§5.2) |
| F#6 `ShmRegion` missing `name_` | Critical | `char name_[NAME_MAX + 1]` member added to `ShmRegion` (§3, §13) |
| F#7 Blocking `pop()` returns void | Critical | `pop()` now returns `Error`; `CounterMismatch` reported rather than infinite spin (§7.1) |
| F#8 Endpoint doesn't validate `InterfaceDesc` | Major | `Endpoint` (opener) compares shared-memory descriptors to `kInterfaceDef_*` constants and throws `LayoutMismatch` on mismatch (§11.1) |
| F#9 `ready_flag` redundancy | Major | `ready_flag` removed from `RecordHeader` (§4, §5.7); protocol simplified to fence + index store |
| F#10 Python/C++ size mismatch | Major | `static_assert(sizeof(...) == python_size)` emitted in every generated header (§9.2) |
| F#11 Counter can't distinguish restart | Major | Per-interface `session_id` in `InterfaceMeta` (§4); receiver resets `expected_counter_` to 0 on session change (§7.3); sender resets counter sequence to 1 on restart; `next_counter` persisted in `InterfaceMeta` but not authoritative across sessions |
| F#12 `shm_open` lacks `O_CLOEXEC` | Major | `O_CLOEXEC` flag + `fcntl(F_SETFD, FD_CLOEXEC)` fallback in `ShmRegion` constructor (§10.2) |
| F#13 `memset` on atomic memory | Major | Use placement-new for `ShmHeader`/`InterfaceMeta`; `memset` only for data slots (§7.3) |
| F#14 Missing bounds checking | Major | `index >= count_` check with `std::out_of_range` in `Endpoint::write` / `Endpoint::read` |
| F#15 Integration test hang | Major | `waitpid` with `WNOHANG` loop + timeout; alternative: use signal alarm |
| F#16 `_reserved` inconsistency | Minor | Layout diagram updated to `_reserved[36]` (ShmHeader, session_id removed) and `_reserved[40]` (InterfaceDesc) matching code |
| F#17 `test_sync.cpp` in tree | Minor | Removed from directory tree; protocol tests absorbed into `test_circular_buffer.cpp` |
| F#18 No bytes size upper bound | Minor | `LPIPE_MAX_BYTES_ATTR = 65536` constant; validation enforces 1..65536 range (§8.2) |
| F#19 Endpoint recomputes total size | Minor | `kTotalShmSize` and per-interface offset constants emitted by generator; `Endpoint` uses them directly (§9.3) |
| F#20 Interface name length | Minor | Validation enforces 1..63 chars; null-termination guaranteed (§8.2) |
| F#21 Missing `NAME_MAX` check | Minor | Name length validated in `ShmRegion` constructor (§15.2) |
| F#22 `-lrt` on modern glibc | Minor | CMake uses `check_library_exists(rt shm_open ...)` for conditional linking (§10.2) |
| F#23 No lock-free check for `uint32_t` | Minor | `static_assert(std::atomic<uint32_t>::is_always_lock_free)` added (§6.1) |
| F#24 `ready_flag` latency on ARM | Minor | Addressed by F#9 — `ready_flag` removed |
| F#25 `get_buffer` return type inconsistency | Minor | `TypedCircularBuffer` safe to return by value (counter state externalized); both documents aligned |
| DA#1 Global Sender/Receiver model incorrect | Critical | Replaced with per-interface `Endpoint` class; each process can be both sender and receiver on different interfaces (§3, §6.2) |
| DA#2 Global `session_id` insufficient | Critical | `session_id` moved from `ShmHeader` to per-interface `InterfaceMeta`; enables independent crash recovery per interface (§4, §7.3) |
| DA#3 Global fcntl lock too restrictive | Critical | Replaced single global write-lock with per-interface byte-range fcntl locks; multiple senders in different processes for different interfaces can coexist (§5.2) |
| DA#4 `InterfaceMeta` missing per-interface state | Critical | Added `session_id` and `sender_pid` to `InterfaceMeta`; `creators_pid` stays in `ShmHeader` (§4, §6.1) |
| DA#5 Separate Sender/Receiver classes | Major | Merged into single `Endpoint` class with `Role` enum and per-interface `InterfaceConfig` (§6.2) |
| R1#C1 First-record counter mismatch | Critical | `expected_counter` initialized to 0; increment-before-compare protocol now produces correct first-pop expectation of 1 (§7.2) |
| R1#C2 Crash-recovery counter reset broken | Critical | Sender resets counter to 1 on restart (new session). Receiver resets `expected_counter` to 0 on `session_id` change (§7.3). Counter sequence is session-local; old `next_counter` not resumed across sessions. |
| R1#M1 Diagram arrow directions | Major | Fixed itf0 and itf2 arrows: Sender → Receiver (data flows rightward) (§3) |
| R1#M2 Startup race condition | Major | Added `ShmHeader.initialized` flag set by creator after all descriptors written; opener spin-waits with acquire-load before validation (§4, §5.3) |
| R1#M3 `next_counter` persisted too late | Major | `meta_->next_counter` now written BEFORE release fence and `write_index` store; release-acquire ordering guarantees visibility (§5.4, §5.8) |
| R1#M4 Non-atomic `session_id`/`sender_pid` | Major | `session_id` changed to `std::atomic<uint64_t>`, `sender_pid` to `std::atomic<uint32_t>`; receiver uses acquire-load; added `uint64_t` lock-free assertion (§6.1) |
| R1#m1 Sender-on-itf0 precondition | Minor | Documented requirement that exactly one process must claim `Sender` for interface 0 (§5.3) |
| R1#m2 OpenOnly fstat size validation | Minor | `ShmRegion::OpenOnly` now validates `st_size >= size` before `mmap` (iteration-1 §1.4) |
| R1#m3 Template body placement | Minor | Explicitly stated that `write<T>`/`read<T>` template bodies must be in header / `endpoint_inl.hpp` (§6.2) |
| R1#m4 Creator-resume desc validation | Minor | Creator on resume path now validates `InterfaceDesc` entries against local config (iteration-4 §4.1) |
| R1#m5 InterfaceState union complexity | Minor | Replaced anonymous union with plain `uint8_t next_counter` and `uint8_t expected_counter` members (§6.2) |
| R1#S1 Page padding optional | Suggestion | Documented as optional; not implemented in generator (§4) |
| R1#S2 `creator_pid` staleness | Suggestion | Added note that `creator_pid` is historical and must not be used for liveness checks (§4 Design Rationale) |
| R1#S3 `name` null-termination | Suggestion | Explicitly stated that `InterfaceDesc.name` is null-terminated via `strncpy` + `name[63] = '\0'` (§4 Design Rationale) |
