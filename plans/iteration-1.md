# Iteration 1: Core Primitives — Shared Memory + Circular Buffer + Synchronization

**Parent plan:** [implementation-plan.md](./implementation-plan.md)
**Depends on:** None

---

## Objective

Build the lowest-level building blocks: the shared-memory RAII wrapper, the lock-free SPSC circular buffer template, the record-header and layout structures, and the error handling skeleton. At the end of this iteration, a single-process unit test can create a shared memory region, write records into a circular buffer, and read them back with counter validation, all using the same byte-layout that will be shared between processes.

### Critical invariants enforced in this iteration

- `expected_counter_` is initialized to **0** (not 1). The read protocol increments `expected_counter` first (0→1), then compares against `record_counter` (1), so the first record matches. (Addresses R1#C1)
- `TypedCircularBuffer` does **not** store counter state as members — counters are passed by mutable reference
- `ready_flag` is **not** present in `RecordHeader` or the sync protocol
- `static_assert(is_always_lock_free)` guards all atomic types in shared memory
- `ShmRegion` stores the shm name for destructor unlink; uses `O_CLOEXEC` + byte-range fcntl lock
- `InterfaceMeta` has per-interface `session_id` (for independent per-interface crash recovery) and `sender_pid` (for per-interface sender tracking)
- `ShmHeader` has `creator_pid` (PID of process that created the shm — the sender of the first interface)
- `Role` enum and `InterfaceConfig` struct are defined for use by the Endpoint in Iteration 4

---

## Output Artifacts

| File | Description |
|------|-------------|
| `include/lpipe/error.hpp` | `lpipe::Error` enum with all error codes (no `NotReady`; add `ShmLockFailed`, `LayoutMismatch`) |
| `include/lpipe/common.hpp` | `ShmHeader` (with `creator_pid`, no `session_id`), `InterfaceDesc`, `RecordHeader` (no `ready_flag`), `InterfaceMeta` (with `session_id`, `sender_pid`, `next_counter`), `InterfaceDef`, `Role` enum, `InterfaceConfig` structs; lock-free `static_assert`s |
| `include/lpipe/shm.hpp` | Declaration of `lpipe::ShmRegion` RAII class (four modes, stores name, O_CLOEXEC, supports byte-range fcntl lock) |
| `include/lpipe/circular_buffer.hpp` | Header-only `lpipe::TypedCircularBuffer<T>` template (counter-by-ref, no ready_flag, pop returns Error) |
| `src/shm.cpp` | Implementation of `lpipe::ShmRegion` |
| `tests/CMakeLists.txt` | Test build configuration |
| `tests/test_shm.cpp` | Unit test: create/open/close/unlink shared memory region; test byte-range fcntl lock exclusivity |
| `tests/test_circular_buffer.cpp` | Unit test: push/pop with counter validation inside a single process (uses `mmap` with `MAP_SHARED \| MAP_ANONYMOUS`) |
| `src/CMakeLists.txt` | Core library build target (conditional `-lrt`) |
| `CMakeLists.txt` | Top-level CMake (skeleton) |

---

## Detailed Implementation Steps

### Step 1.1: Create directory structure and top-level CMakeLists.txt

1. Create the directory tree as specified in the architecture (`include/lpipe/`, `src/`, `tests/`)
2. Write `CMakeLists.txt` at project root:
   - `cmake_minimum_required(VERSION 3.25)`
   - `project(lpipe VERSION 1.0.0 LANGUAGES CXX)`
   - Set `CMAKE_CXX_STANDARD 17`, `CMAKE_CXX_STANDARD_REQUIRED ON`, `CMAKE_CXX_EXTENSIONS OFF`
   - Add compiler flags: `-Wall -Wextra -Wpedantic`; for Release: `-O3 -DNDEBUG -march=native`
   - `add_subdirectory(src)`
   - `enable_testing()` + `add_subdirectory(tests)`
3. Write `src/CMakeLists.txt`:
   - `add_library(lpipe_core STATIC shm.cpp)`
   - `target_include_directories(lpipe_core PUBLIC ${CMAKE_SOURCE_DIR}/include)`
   - Use `include(CheckLibraryExists)` + `check_library_exists(rt shm_open "" HAVE_RT)` to conditionally link `rt` only when needed

### Step 1.2: Implement error codes (`include/lpipe/error.hpp`)

1. Define namespace `lpipe`
2. Define `enum class Error : int32_t` with these codes:
   ```cpp
   Ok              =  0,
   BufferFull      = -1,
   BufferEmpty     = -2,
   // NotReady removed (-3 gap intentional)
   CounterMismatch = -4,
   ShmCreateFailed = -10,
   ShmOpenFailed   = -11,
   ShmTruncFailed  = -12,
   ShmMapFailed    = -13,
   ShmLockFailed   = -14,   // fcntl lock failure (another sender for this interface)
   InvalidArg      = -20,
   InvalidLayout   = -21,
   LayoutMismatch  = -22,   // InterfaceDesc mismatch
   ```
3. Provide a `const char* error_string(Error e)` helper function
4. Ensure the header is self-contained (includes `<cstdint>`)

### Step 1.3: Implement shared layout structures (`include/lpipe/common.hpp`)

1. Include `<cstdint>`, `<cstddef>`, `<atomic>`, `<type_traits>`
2. Define `LPIPE_MAGIC = 0x4C504950`, `LPIPE_VERSION = 1`, `LPIPE_MAX_INTERFACES = 64`
3. Define `enum class Role : uint8_t { Sender = 0, Receiver = 1 };`
4. Define `struct alignas(64) ShmHeader` (exactly 64 bytes, **no `session_id`** — session tracking is per-interface):
   - `uint32_t magic`, `uint32_t version`, `uint32_t interface_count`
   - `uint32_t initialized`       — **0=creating, 1=ready**. Set by creator after all descriptors & metadata are fully written; opener spin-reads until 1 before validating layout (addresses R1#M2 startup race)
   - `uint64_t total_size`
   - `uint32_t creator_pid`      — PID of process that created the shm (sender of first interface)
   - `uint8_t _reserved[32]`     — padding to 64 bytes (was 36; initialized field uses the implicit padding slot between interface_count and total_size)
   - `static_assert(sizeof(ShmHeader) == 64)`
   - **Justification**: `session_id` moved to `InterfaceMeta` so each interface can have independent session tracking. `creator_pid` stays in ShmHeader for the shm-level creator identity. `initialized` prevents opener from reading partially-written layout.
5. Define `struct InterfaceDesc` (exactly 128 bytes):
   - `char name[64]`, `uint32_t max_records`, `uint32_t record_size`
   - `uint64_t buffer_offset`, `uint64_t meta_offset`
   - `uint8_t _reserved[40]`
   - `static_assert(sizeof(InterfaceDesc) == 128)`
6. Define `struct RecordHeader` (exactly 16 bytes):
   - **No `ready_flag` member** — synchronization via indices only
   - `uint8_t record_counter`
   - `uint8_t _reserved[7]`
   - `uint64_t tx_timestamp_ns`
   - `static_assert(sizeof(RecordHeader) == 16)`
7. Define `struct alignas(64) InterfaceMeta` (exactly 64 bytes, with per-interface session tracking):
   - `std::atomic<uint32_t> write_index`
   - `std::atomic<uint32_t> read_index`
   - `std::atomic<uint64_t> session_id` — **per-interface**: release-store by sender on restart; acquire-load by receiver for safe cross-process restart detection (addresses R1#M4 non-atomic session_id)
   - `std::atomic<uint32_t> sender_pid` — PID of the sender for THIS interface (0 = none); atomic for safe cross-process read
   - `uint8_t next_counter`           — persisted on every push (best-effort, not authoritative across sessions)
   - `uint8_t _padding[43]`           — pad to 64 bytes (same as before; atomics same size as plain types on x86-64/ARMv8)
   - `static_assert(sizeof(InterfaceMeta) == 64)`
   - **Justification**: Each interface has its own `session_id` because different senders can crash/restart independently. `sender_pid` enables per-interface sender conflict detection. Making `session_id` atomic prevents compiler/CPU reordering of the session check relative to `write_index` acquire-load.
8. Define `struct InterfaceDef`:
   - `const char* name`, `uint32_t max_records`, `uint32_t record_size`, `uint32_t record_align`
9. Define `struct InterfaceConfig` (for use by Endpoint in iteration 4):
   - `InterfaceDef def`
   - `Role role`
10. Add lock-free assertions at file scope:
     ```cpp
     static_assert(std::atomic<uint32_t>::is_always_lock_free,
         "lpipe requires lock-free std::atomic<uint32_t>");
     static_assert(std::atomic<uint64_t>::is_always_lock_free,
         "lpipe requires lock-free std::atomic<uint64_t> (session_id on 64-bit platforms)");
     static_assert(std::atomic<uint8_t>::is_always_lock_free,
         "lpipe requires lock-free std::atomic<uint8_t>");
     ```

### Step 1.4: Implement shared memory RAII wrapper (`include/lpipe/shm.hpp` + `src/shm.cpp`)

1. Declare class `ShmRegion`:
   ```cpp
   class ShmRegion {
   public:
       enum class Mode {
           CreateOnly,    // O_CREAT | O_EXCL | O_RDWR — fails if exists
           OpenOnly,      // O_RDWR — fails if doesn't exist
           CreateOrOpen,  // tries CreateOnly, falls back to OpenOnly — used by shm creator (sender of first interface)
           Recreate,      // O_CREAT | O_RDWR (no O_EXCL) + ZERO — explicit cleanup
       };

       // Create or open a named shared memory region.
       // Returns whether this call created a fresh segment (true) or opened existing (false).
       ShmRegion(const char* name, size_t size, Mode mode, bool* out_created = nullptr);

       // Not copyable
       ShmRegion(const ShmRegion&) = delete;
       ShmRegion& operator=(const ShmRegion&) = delete;

       // Movable
       ShmRegion(ShmRegion&& other) noexcept;
       ShmRegion& operator=(ShmRegion&& other) noexcept;

       // Destroy: unmap, close fd, release fcntl locks; if creator, unlink
       ~ShmRegion();

       void*       data()       noexcept;
       const void* data() const noexcept;
       size_t      size() const noexcept;
       int         fd()   const noexcept;
       bool        is_creator() const noexcept;

       // Acquire a byte-range write-lock on a specific portion of the shm fd.
       // Used for per-interface sender exclusivity.
       // Returns true on success, false if lock is already held by another process.
       bool acquire_byte_range_lock(off_t offset, off_t length);

   private:
       void*  data_   = nullptr;
       size_t size_   = 0;
       int    fd_     = -1;
       bool   owner_  = false;   // true if this process should unlink on destruction
       char   name_[256];        // stored for destructor shm_unlink (NAME_MAX=255 + null)
   };
   ```
2. Implement constructor:
   - **Store the name** by copying `name` into `name_[256]` (truncate if >255; validate length ≤ `NAME_MAX`).
   - **Mode::CreateOnly**: `shm_open(name, O_CREAT | O_RDWR | O_EXCL | O_CLOEXEC, 0600)`. On `EEXIST`, throw `std::runtime_error("shm segment already exists")`.
    - **Mode::OpenOnly**: `shm_open(name, O_RDWR | O_CLOEXEC, 0)`. On `ENOENT`, retry with exponential backoff (1ms→2ms→4ms... max ~1s), then throw.
      - After successful `shm_open`, call `fstat(fd, &st)` and verify `st.st_size >= static_cast<off_t>(size)`. If the actual file size is smaller than expected (e.g., creator used different config, or segment is truncated), throw `std::runtime_error("shm size mismatch: expected >= N, got M")`. This prevents `SIGBUS` on access past the file size. (Addresses R1#m2)
    - **Mode::CreateOrOpen**: First try `O_CREAT | O_EXCL` (like CreateOnly). If `EEXIST`, fall back to `O_RDWR` (like OpenOnly). Set `out_created` accordingly. Set `owner_ = false` for open existing, `true` for fresh create. **On open-existing path, also perform the `fstat` size check described above.**
   - **Mode::Recreate**: `shm_open(name, O_CREAT | O_RDWR | O_CLOEXEC, 0600)`. Always `owner_ = true`.
   - **On fresh creation** (CreateOnly success, Recreate): call `ftruncate(fd, size)`.
   - **O_CLOEXEC fallback**: If the kernel doesn't support `O_CLOEXEC`, call `fcntl(fd, F_SETFD, FD_CLOEXEC)` immediately after `shm_open`.
   - **NOTE**: The global `fcntl` write-lock (from the old design) is **removed** from the `ShmRegion` constructor. Per-interface byte-range locking is handled by `acquire_byte_range_lock()` and called by the `Endpoint` (Iteration 4) for each interface where the role is Sender.
   - **mmap**: `mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)`. Throw on failure.
3. Implement `acquire_byte_range_lock(off_t offset, off_t length) -> bool`:
   - Use `struct flock` with `l_type = F_WRLCK`, `l_whence = SEEK_SET`, `l_start = offset`, `l_len = length`.
   - Call `fcntl(fd_, F_SETLK, &lock)`.
   - Return `true` on success, `false` if `errno == EAGAIN || errno == EACCES`.
   - Throw `std::runtime_error` on unexpected errors.
4. Implement move constructor/assignment: transfer ownership of `data_`, `size_`, `fd_`, `owner_`, `name_`; set source to default values.
5. Implement destructor:
   - `munmap(data_, size_)`
   - `close(fd_)`  (releases all fcntl locks automatically)
   - If `owner_`: `shm_unlink(name_)`  (name now available from `name_` member)

### Step 1.5: Implement lock-free SPSC circular buffer (`include/lpipe/circular_buffer.hpp`)

1. This is a **header-only** template class — no `.cpp` file.
2. Template parameter: `typename T` (the user-defined POD struct).
3. Constructor:
   - `TypedCircularBuffer(void* buffer_base, InterfaceMeta* meta, uint32_t max_records, uint32_t record_size)`
   - Store all parameters as private members.
   - **No `last_counter_` or `expected_counter_` members.** Counter state is passed by mutable reference.
4. `try_push(const T& data, uint8_t& next_counter) -> Error`:
   - Load `meta_->read_index` with `memory_order_acquire`.
   - Compute effective `write_index` from `meta_->write_index.load(memory_order_relaxed)` (sender owns it).
   - Compute `free = max_records - (write_index - read_index)`.
   - If `free == 0`, return `Error::BufferFull`.
   - Compute `slot = write_index % max_records`.
   - Get pointer to `RecordHeader* hdr = reinterpret_cast<RecordHeader*>(static_cast<uint8_t*>(buffer_base_) + slot * record_size_)`.
    - Copy user data: `std::memcpy(reinterpret_cast<uint8_t*>(hdr) + sizeof(RecordHeader), &data, sizeof(T))`.
    - Increment and write counter: `next_counter = (next_counter + 1) & 0xFF`; `hdr->record_counter = next_counter`.
    - Timestamp: `timespec ts; clock_gettime(CLOCK_MONOTONIC_RAW, &ts); hdr->tx_timestamp_ns = ts.tv_sec * 1'000'000'000ULL + ts.tv_nsec;`.
    - **Persist counter FIRST**: `meta_->next_counter = next_counter;` (non-atomic store; ordered by the release fence below — addresses R1#M3).
    - **Fence**: `std::atomic_thread_fence(std::memory_order_release)`. This ensures all previous stores (data, counter, timestamp, next_counter) are globally visible before the write_index advance.
    - Increment: `meta_->write_index.store(write_index + 1, std::memory_order_release)`.
    - Return `Error::Ok`.
5. `try_pop(T& data, uint8_t& expected_counter, uint64_t* out_ts = nullptr, uint8_t* out_counter = nullptr) -> Error`:
   - Load `meta_->write_index` with `memory_order_acquire`.
   - Compute `read_index` from `meta_->read_index.load(memory_order_relaxed)` (receiver owns it).
   - If `write_index == read_index`, return `Error::BufferEmpty`.
   - Compute `slot = read_index % max_records`.
   - Get `RecordHeader* hdr`.
   - **No ready-flag spin loop.** The acquire-load of `write_index` guarantees data visibility.
   - Increment expected: `expected_counter = (expected_counter + 1) & 0xFF`.
   - Validate counter: if `hdr->record_counter != expected_counter`, return `Error::CounterMismatch`.
   - Copy data: `std::memcpy(&data, reinterpret_cast<uint8_t*>(hdr) + sizeof(RecordHeader), sizeof(T))`.
   - Capture timestamp and counter if output pointers are non-null.
   - Increment read_index: `meta_->read_index.store(read_index + 1, std::memory_order_release)`.
   - Return `Error::Ok`.
6. `push(const T& data, uint8_t& next_counter) -> Error` (blocking):
   - Loop calling `try_push(data, next_counter)`, with `std::this_thread::yield()` on `BufferFull`.
   - Return the error (will be `Ok` on success after wait; unrecoverable errors are not expected from `try_push`).
7. `pop(T& data, uint8_t& expected_counter) -> Error` (blocking):
   - Loop calling `try_pop(data, expected_counter)`.
   - If `BufferEmpty`: `std::this_thread::yield()`, continue.
   - If `CounterMismatch`: **return immediately** — do not spin forever on unrecoverable integrity failure.
   - On `Ok`: return `Ok`.
8. Query methods:
   - `available()`: `write_index - read_index`
   - `free_slots()`: `max_records - available()`
   - `empty()`: `available() == 0`
   - `full()`: `free_slots() == 0`

### Step 1.6: Write unit tests

1. `tests/CMakeLists.txt`:
   - Define helper function `add_lpipe_test(name)` that creates executable, links `lpipe_core`, and registers with CTest.
   - Call `add_lpipe_test(test_shm)` and `add_lpipe_test(test_circular_buffer)`.
2. `tests/test_shm.cpp`:
   - Test 1: Create a region (CreateOnly), write known data, close, open with OpenOnly, verify data persists.
   - Test 2: CreateOnly on same name twice — second call must throw (EEXIST detection).
   - Test 3: CreateOrOpen — first call creates (verify `out_created=true`), second call opens existing (verify `out_created=false`).
   - Test 4: Recreate — overwrites existing segment, zeros content.
   - Test 5: Byte-range fcntl lock exclusivity — open shm, acquire byte-range lock on range [0, 64), then attempt to acquire same range in child process (via fork); child must fail. Verify that a different range (e.g., [64, 128)) can be locked by a different process.
   - Test 6: OpenOnly on non-existent name — verify it retries and eventually throws after timeout.
   - Test 7: Move semantics — move-construct, verify old object is in valid empty state.
   - Test 8: Verify `O_CLOEXEC` — after fork+exec, child process should not hold the fd (optional; OS-dependent).
   - Test 9: After close, byte-range lock is released — open, lock, close, re-open, lock same range (must succeed).
3. `tests/test_circular_buffer.cpp`:
   - Set up: allocate a buffer of `sizeof(RecordHeader) + sizeof(TestStruct)` * max_records + `sizeof(InterfaceMeta)` in a `MAP_SHARED | MAP_ANONYMOUS` mmap region.
   - Cast portions to `InterfaceMeta*` and pass to `TypedCircularBuffer`.
    - **Declare local `uint8_t next_counter = 0;` (SPSC writer) and `uint8_t expected_counter = 0;` (SPSC reader) outside the buffer, passed by reference.**
    - Test 1: Push one record, pop it, verify data matches, counter is 1.
    - Test 2: Push `max_records` records, verify `try_push` returns `BufferFull`.
    - Test 3: Pop all, verify `try_pop` returns `BufferEmpty`.
    - Test 4: Push N records, pop N/2, push N/2 more — verify wrap-around works.
    - Test 5: Counter mismatch detection — manually corrupt a `record_counter` in the buffer, verify `try_pop` returns `CounterMismatch`.
    - Test 6: Blocking `pop()` returns `CounterMismatch` on corruption (does not spin forever).
    - Test 7: Timestamp — push record, pop, verify `tx_timestamp_ns` is non-zero and monotonic.
    - Test 8: Verify that `expected_counter` starts at 0, increments to 1 on first pop, and matches the first record's counter of 1 (tests R1#C1 fix).
    - Test 9: Create two buffer objects from the same memory, verify they both work correctly (tests F#2 fix — counter state is external).
    - Test 10: Verify `session_id` and `sender_pid` fields in `InterfaceMeta` are properly accessible (set/get round-trip, atomic operations) and default to 0.
    - Test 11: Verify `creator_pid` and `initialized` in `ShmHeader` are properly accessible.

---

## Test Strategy

- **Build**: `mkdir build && cd build && cmake .. -DCMAKE_BUILD_TYPE=Debug && make`
- **Run**: `ctest --output-on-failure`
- **ThreadSanitizer** (recommended): `cmake .. -DCMAKE_CXX_FLAGS="-fsanitize=thread" && make && ./tests/test_circular_buffer`
- **Valgrind**: `valgrind --leak-check=full ./tests/test_shm`

---

## Acceptance Criteria

- [ ] `cmake --build build` succeeds with zero warnings at `-Wall -Wextra -Wpedantic`
- [ ] All tests pass (`ctest` returns 0)
- [ ] `TypedCircularBuffer` can push and pop records with correct data (counter by reference)
- [ ] Buffer full and empty conditions are correctly detected
- [ ] Record counter is validated on read (first record counter = 1, expected starts at 0, increments to 1 on first pop)
- [ ] `CounterMismatch` correctly detected when counter is corrupted
- [ ] Blocking `pop()` returns `Error::CounterMismatch` (not infinite spin) on corruption
- [ ] `ShmRegion` creates and re-opens shared memory correctly; `O_EXCL` prevents double-create
- [ ] `ShmRegion` stores name and calls `shm_unlink` in destructor
- [ ] `ShmRegion::OpenOnly` validates `fstat` size ≥ expected before `mmap` (R1#m2)
- [ ] Byte-range fcntl lock works: same range denied in second process, different range allowed
- [ ] Byte-range lock auto-releases on fd close
- [ ] `InterfaceMeta` includes `session_id` (atomic), `sender_pid` (atomic), `next_counter` with correct sizeof 64
- [ ] `ShmHeader` includes `creator_pid`, `initialized` flag; no `session_id`; sizeof 64
- [ ] `Role` enum and `InterfaceConfig` struct compile and are accessible
- [ ] Lock-free assertions pass at compile time (including `uint64_t`) 
- [ ] No undefined behavior (passes Valgrind/TSan cleanly)
- [ ] No external library dependencies linked
