# Iteration 3: Core Library Changes

## Goal
Refactor the C++ core library for the service-oriented architecture model. This is the largest and most critical iteration.

## Scope

### 3.1 Update `include/lpipe/common.hpp`

**LPIPE_VERSION bump:**
```cpp
// BEFORE:
static constexpr uint32_t LPIPE_VERSION = 1;

// AFTER:
static constexpr uint32_t LPIPE_VERSION = 2;  // InterfaceMeta layout changed
```
This ensures v1 and v2 shared memory segments are not silently misinterpreted. The `endpoint.cpp` validation code checks `hdr->version == LPIPE_VERSION`, so v1 segments will be rejected with a clear error message.

**Role enum:**
```cpp
// BEFORE (v1):
enum class Role : uint8_t {
    Sender   = 0,
    Receiver = 1,
};

// AFTER (v2):
enum class Role : uint8_t {
    Owner  = 0,   // Creates/owns the shm, writes ALL interfaces, can also read
    Reader = 1,   // Opens existing shm, reads ALL interfaces (cannot write)
};
```

**ShmHeader change:**
```cpp
// BEFORE:
uint32_t creator_pid;

// AFTER:
uint32_t owner_pid;
```
Comment updated: `// PID of the Owner process`

**InterfaceMeta simplification:**
```cpp
// BEFORE (v1):
struct alignas(64) InterfaceMeta {
    std::atomic<uint32_t> write_index;
    std::atomic<uint32_t> read_index;
    std::atomic<uint64_t> session_id;
    std::atomic<uint32_t> sender_pid;   // REMOVED
    uint8_t               next_counter; // REMOVED
    uint8_t               _padding[43];
};

// AFTER (v2):
struct alignas(64) InterfaceMeta {
    std::atomic<uint32_t> write_index;         // offset 0
    std::atomic<uint32_t> read_index;          // offset 4
    std::atomic<uint64_t> session_id;          // offset 8 — per-interface: incremented by Owner on restart
    uint8_t               _padding[48];        // offset 16 — reserved for future use
};
```

Layout verification:
- Before: 4 + 4 + 8 + 4 + 1 + 43 = 64 (correct)
- After:  4 + 4 + 8 + 48 = 64 (correct)
- `sizeof(InterfaceMeta)` remains 64 bytes
- `alignof(InterfaceMeta)` remains 64 (via `alignas(64)`)
- Field offsets: `write_index` at 0, `read_index` at 4, `session_id` at 8, `_padding` at 16
- Note: `session_id` is at the same offset (8-15) as v1 — the first 16 bytes are unchanged

**InterfaceConfig removal:**
```cpp
// BEFORE (v1):
struct InterfaceConfig {
    InterfaceDef def;
    Role         role;
};

// AFTER (v2):
// InterfaceConfig is REMOVED entirely.
// The Endpoint constructor takes (const InterfaceDef* defs, uint32_t count, ...) directly.
// Role is per-Endpoint, not per-interface.
```

### 3.2 Update `include/lpipe/error.hpp`

**Add new error code:**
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
    AccessDenied    = -30,   // NEW: Reader attempted to write
};
```

**Update `error_string()`:**
```cpp
case Error::AccessDenied: return "Access denied (Reader cannot write)";
```

### 3.3 Update `include/lpipe/endpoint.hpp`

**Class declaration changes:**

```cpp
class Endpoint {
public:
    // Constructor: takes a single Role for ALL interfaces.
    // InterfaceConfig removed — uses InterfaceDef array directly.
    Endpoint(const InterfaceDef* defs, uint32_t count,
             Role role, const char* shm_name);

    ~Endpoint();

    // Write: only valid for Role::Owner.
    // Returns AccessDenied if role_ == Role::Reader.
    template<typename T>
    Error write(uint32_t index, const T& data);

    // Read: valid for both Owner and Reader.
    // IMPORTANT: only one process should call read() per interface at a time
    // (SPSC invariant). Owner-read is for diagnostic use when no Reader is attached.
    template<typename T>
    Error read(uint32_t index, T& data,
               uint64_t* out_timestamp_ns = nullptr,
               uint8_t*  out_counter = nullptr);

    // Query role (no index — single role for the entire endpoint).
    Role     role() const noexcept;
    uint32_t count() const noexcept;
    const ShmHeader* header() const;

private:
    struct InterfaceState {
        uint8_t*        buffer_base;
        InterfaceMeta*  meta;
        uint32_t        max_records;
        uint32_t        record_size;
        uint8_t         next_counter;          // meaningful when role_ == Owner
        uint8_t         expected_counter;      // meaningful for read (BOTH Owner and Reader)
        uint64_t        last_seen_session_id;  // for read: detect Owner restart (BOTH Owner and Reader)
    };

    ShmRegion                    shm_;
    std::vector<InterfaceState>  interfaces_;
    uint32_t                     count_;
    Role                         role_;         // single role for entire config
};
```

**Key InterfaceState changes from v1:**
- `Role role` field removed (no longer needed — `role_` is at Endpoint level)
- `expected_counter` and `last_seen_session_id` are now meaningful for BOTH Owner and Reader (Owner can also read)
- The Owner initializes both write-side state (`next_counter = 0`) AND read-side state (`expected_counter = 0`, `last_seen_session_id = UINT64_MAX`) for all interfaces

**Template method changes:**

`write()`:
```cpp
template<typename T>
Error Endpoint::write(uint32_t index, const T& data) {
    if (index >= count_) {
        throw std::out_of_range(
            "write: interface index " + std::to_string(index) +
            " out of bounds (count=" + std::to_string(count_) + ")");
    }

    // Access check: only Owner can write
    if (role_ != Role::Owner) {
        return Error::AccessDenied;
    }

    auto& state = interfaces_[index];
    TypedCircularBuffer<T> buffer(state.buffer_base, state.meta,
                                   state.max_records, state.record_size);
    return buffer.try_push(data, state.next_counter);
}
```
The old `assert(state.role == Role::Sender)` is replaced with a runtime `AccessDenied` return.

`read()`:
```cpp
template<typename T>
Error Endpoint::read(uint32_t index, T& data,
                      uint64_t* out_timestamp_ns, uint8_t* out_counter) {
    if (index >= count_) {
        throw std::out_of_range(
            "read: interface index " + std::to_string(index) +
            " out of bounds (count=" + std::to_string(count_) + ")");
    }

    auto& state = interfaces_[index];
    // No role check — both Owner and Reader can read.

    // Detect Owner restart: check per-interface session_id with acquire
    uint64_t current_session = state.meta->session_id.load(std::memory_order_acquire);

    // Lazy init: capture current session_id on first read() call
    if (state.last_seen_session_id == UINT64_MAX) {
        state.last_seen_session_id = current_session;
    }

    if (current_session != state.last_seen_session_id) {
        // Owner restarted — reset expected counter
        state.expected_counter = 0;
        state.last_seen_session_id = current_session;
    }

    TypedCircularBuffer<T> buffer(state.buffer_base, state.meta,
                                   state.max_records, state.record_size);
    return buffer.try_pop(data, state.expected_counter,
                           out_timestamp_ns, out_counter);
}
```
The old `assert(state.role == Role::Receiver)` is removed — no role check on `read()`.

### 3.4 Update `src/endpoint.cpp`

**Constructor — key changes:**

1. **Constructor signature**: Takes `(const InterfaceDef* defs, ...)` instead of `(const InterfaceConfig* configs, ...)`. Uses `defs[i]` directly instead of `configs[i].def`.

2. **Single Role parameter**: `role_` is set from constructor argument, not derived from per-interface configs.

3. **Owner/Reader determination**: Replaces the old "is sender of interface 0" logic:
   ```cpp
   // BEFORE:
   bool is_creator = (count > 0 && configs[0].role == Role::Sender);
   
   // AFTER:
   bool is_owner = (role_ == Role::Owner);
   ```

4. **ShmRegion mode**:
   - Owner → `ShmRegion::Mode::CreateOrOpen`
   - Reader → `ShmRegion::Mode::OpenOnly`

5. **Config-level fcntl lock** (Owner only): After creating/opening the shm, the Owner acquires a write-lock on the ShmHeader range:
   ```cpp
   if (is_owner) {
   #ifndef LPIPE_NO_FCNTL_LOCK
       if (!shm_.acquire_byte_range_lock(0, sizeof(ShmHeader))) {
           throw std::runtime_error(
               "ShmLockFailed: another process is Owner for this config");
       }
   #endif
   }
   ```
   This replaces all per-interface byte-range locks. The guard wraps a single lock acquisition, not a per-interface loop.

6. **Layout initialization** (fresh create):
   - `hdr->owner_pid = getpid()` (renamed from `creator_pid`)
   - `hdr->version = LPIPE_VERSION` (now 2)
   - All interfaces get `session_id` initialized to 1 (since Owner writes all of them)
   - No per-interface `sender_pid` or `next_counter` setup

7. **Per-interface init** (Step D):
   - Remove all per-interface role branching (`if configs[i].role == Role::Sender` / `else`)
   - Remove per-interface fcntl lock acquisition
   - Remove `InterfaceState::role` field assignment
   - **Owner**: For all interfaces, set `next_counter = 0` (write side), AND `expected_counter = 0`, `last_seen_session_id = UINT64_MAX` (read side — Owner can also read)
   - **Owner**: On resume (not fresh create), increment `session_id` on all interfaces
   - **Reader**: For all interfaces, set `expected_counter = 0`, `last_seen_session_id = UINT64_MAX`
   - `InterfaceDesc` validation against configs remains the same but uses `defs[i]` instead of `configs[i].def`

8. **`sender_pid` removal**: Remove all code that reads/writes `InterfaceMeta.sender_pid` (including the `sender_pid.store(getpid(), ...)` call).

9. **`next_counter` persistence removal**: The line `meta->next_counter = 0` (and `state.meta->next_counter = 0`) is removed since `next_counter` is no longer a field in `InterfaceMeta`.

### 3.5 Update `include/lpipe/circular_buffer.hpp`

**Remove `next_counter` persistence from `try_push()`:**

```cpp
// BEFORE:
// Persist next_counter BEFORE the release fence
meta_->next_counter = next_counter;

// AFTER:
// (this line is REMOVED — next_counter is purely local to Endpoint::InterfaceState)
```

No other changes needed to `TypedCircularBuffer`. The `try_pop()` method doesn't reference `next_counter` — it only uses `expected_counter` passed by reference and `record_counter` from the record header.

### 3.6 Accessor Changes

```cpp
// endpoint.cpp
Role Endpoint::role() const noexcept {
    return role_;
}

uint32_t Endpoint::count() const noexcept {
    return count_;
}
```

The old `role(uint32_t index)` with bounds checking is removed (replaced by parameterless `role()`).

### 3.7 Remove `LPIPE_NO_FCNTL_LOCK` Guard Scope

The `#ifndef LPIPE_NO_FCNTL_LOCK` guard now wraps a single config-level lock instead of per-interface locks. The guard is applied once in the constructor after shm creation, not in a per-interface loop.

## Test Strategy

### Unit Tests (to be implemented in Iteration 5, but specified here):

| Test | Description |
|------|-------------|
| Owner creates shm | Construct Owner Endpoint, verify shm exists, header has correct magic/version(2)/owner_pid |
| Reader opens shm | Construct Reader Endpoint after Owner created shm, verify can read header |
| Owner writes, Reader reads | Owner writes N records, Reader reads N records, verify data matches |
| Reader cannot write | Call `write()` on Reader Endpoint, verify returns `Error::AccessDenied` |
| Owner can read own data | Owner writes then immediately reads back, verify data matches (single consumer — no concurrent Reader) |
| Duplicate Owner fails | Two Owner Endpoints for same config → second throws `ShmLockFailed` |
| Config-level fcntl lock | Owner holds lock, second process cannot acquire same ShmHeader range |
| `LPIPE_NO_FCNTL_LOCK` mode | With flag defined, duplicate Owner does NOT throw — test skipped or passes |
| Crash recovery (Owner restart) | Owner writes, crashes, restarts; Reader detects session_id change, reads new records |
| Layout mismatch | Reader with different interface count/record_size throws `LayoutMismatch` |
| Version mismatch | v1 segment opened by v2 Reader → version check fails with clear error |
| `InterfaceMeta` layout | Verify `sizeof(InterfaceMeta) == 64`, fields at correct offsets (write_index:0, read_index:4, session_id:8, _padding:16) |

### Compile-time checks:
- `static_assert(sizeof(InterfaceMeta) == 64)` in `common.hpp` (already present)
- `static_assert(sizeof(ShmHeader) == 64)` (already present)
- Verify lock-free atomics `static_assert` still pass
- `LPIPE_VERSION == 2` check

## Output Artifacts
| Artifact | Action |
|----------|--------|
| `include/lpipe/common.hpp` | MODIFY (LPIPE_VERSION=2, Role, ShmHeader, InterfaceMeta, remove InterfaceConfig) |
| `include/lpipe/error.hpp` | MODIFY (add AccessDenied) |
| `include/lpipe/endpoint.hpp` | MODIFY (constructor takes InterfaceDef*, role(), write returns AccessDenied, read no role check, InterfaceState simplified) |
| `src/endpoint.cpp` | MODIFY (remove per-iface role logic, config-level lock, owner_pid rename, Owner init of read-side state, use defs[i] directly) |
| `include/lpipe/circular_buffer.hpp` | MODIFY (remove `meta_->next_counter` persistence) |

## Dependencies
- Iteration 2 (generated headers with kShmName, namespaces, config-specific filenames)
- Iteration 1 (config files, schema)

## Risk Assessment
- **High risk**: This is the core refactoring. `InterfaceMeta` layout change breaks binary compatibility with v1 — `LPIPE_VERSION` bump from 1 to 2 enforces this. All per-interface role logic is removed. The config-level fcntl lock must be tested thoroughly.
- **Mitigation**: The `InterfaceMeta` struct still has `session_id` at the same offset (bytes 8-15). Only the fields after byte 16 change. `write_index` and `read_index` are at the same offsets as before. The version check prevents misinterpretation of old segments.
- The `circular_buffer.hpp` change (removing `next_counter` persistence) is local and doesn't affect the ring buffer protocol.
- `InterfaceConfig` removal is a mechanical change — all code using `InterfaceConfig` switches to `InterfaceDef` directly, and the Endpoint constructor takes `(const InterfaceDef* defs, ...)`.
- Owner initialization of read-side state (`expected_counter`, `last_seen_session_id`) ensures the Owner can call `read()` without undefined behavior. This adds minimal overhead (two assignments per interface in the constructor).
