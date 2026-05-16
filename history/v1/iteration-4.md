# Iteration 4: Endpoint API & Integration

**Parent plan:** [implementation-plan.md](./implementation-plan.md)
**Depends on:** Iteration 1 (core primitives), Iteration 3 (code generation)

---

## Objective

Build the `Endpoint` class — a single RAII class that handles both sender and receiver roles per interface. Based on a per-interface `InterfaceConfig` array, the Endpoint:
- Creates or opens shared memory (the sender of the first interface creates; the other process opens)
- Initializes per-interface state (counter, session tracking)
- Provides `write()` for interfaces where role is Sender, `read()` for interfaces where role is Receiver
- Enforces per-interface sender exclusivity via byte-range fcntl locks
- Supports crash recovery per interface (independent `session_id` per interface)

Write an integration test that spawns two processes, each with mixed roles, and validates end-to-end communication.

---

## Output Artifacts

| File | Description |
|------|-------------|
| `include/lpipe/endpoint.hpp` | `lpipe::Endpoint` class declaration (owns per-interface counter arrays for both roles) |
| `src/endpoint.cpp` | `Endpoint` implementation (CreateOrOpen or OpenOnly based on role of first interface, placement-new init, per-interface byte-range fcntl locks, session_id tracking) |
| `tests/test_integration.cpp` | End-to-end test: fork with timeout, two Endpoints with per-interface roles |
| `examples/endpoint_A_example.cpp` | Example: Process A (sender of itf0 & itf2, receiver of itf1) |
| `examples/endpoint_B_example.cpp` | Example: Process B (receiver of itf0 & itf2, sender of itf1) |
| `examples/CMakeLists.txt` | Example build targets |

---

## Detailed Implementation Steps

### Step 4.1: Implement `Endpoint` class (`include/lpipe/endpoint.hpp` + `src/endpoint.cpp`)

1. Class design:
   ```cpp
   // endpoint.hpp
   namespace lpipe {

   class Endpoint {
   public:
       // configs: array of InterfaceConfig, one per interface.
       // count:   number of interfaces.
       // shm_name: e.g., "/lpipe_myapp"
       //
       // Shm creation logic:
       //   If this Endpoint's role for configs[0] (first interface) is Sender:
       //     - Uses ShmRegion::Mode::CreateOrOpen.
       //     - On fresh create: writes ShmHeader (magic, version, count, total_size,
       //       creator_pid=getpid()), InterfaceDesc entries, initializes InterfaceMeta.
       //     - On resume (prior crash): validates ShmHeader, does NOT zero region.
       //   If this Endpoint's role for configs[0] is Receiver:
       //     - Uses ShmRegion::Mode::OpenOnly (retries if shm not yet created).
       //     - Validates ShmHeader and InterfaceDesc entries against configs.
       //
       // Per-interface initialization:
       //   For each interface i in [0, count):
       //     If configs[i].role == Sender:
       //       - Acquire byte-range fcntl write-lock on InterfaceMeta region
       //         [meta_offset, meta_offset + sizeof(InterfaceMeta)).
       //         On failure: throw std::runtime_error("ShmLockFailed").
       //       - Write sender_pid = getpid() into InterfaceMeta.sender_pid.
       //       - Increment InterfaceMeta.session_id (new session).
       //       - If fresh create: next_counter = 0.
       //       - If resume: next_counter = InterfaceMeta.next_counter (from shm).
       //       - Store state with next_counter in InterfaceState.
       //     If configs[i].role == Receiver:
       //       - Store state with expected_counter = 1.
       //       - Record last_seen_session_id = InterfaceMeta.session_id.
       Endpoint(const InterfaceConfig* configs, uint32_t count,
                const char* shm_name);

       ~Endpoint();

       // Write a record to interface #index.
       // Only valid if this endpoint's role for this interface is Sender.
       // Bounds-checked: throws std::out_of_range if index >= count_.
       template<typename T>
       Error write(uint32_t index, const T& data);

       // Read a record from interface #index.
       // Only valid if this endpoint's role for this interface is Receiver.
       // Bounds-checked: throws std::out_of_range if index >= count_.
       // On session_id change (sender restart), auto-resets expected_counter to 1.
       template<typename T>
       Error read(uint32_t index, T& data,
                  uint64_t* out_timestamp_ns = nullptr,
                  uint8_t*  out_counter = nullptr);

       // Query role for a given interface.
       Role     role(uint32_t index) const;
       uint32_t count() const noexcept;
       const ShmHeader* header() const;

   private:
        struct InterfaceState {
            uint8_t*        buffer_base;      // pointer to slot 0 in shm
            InterfaceMeta*  meta;             // pointer to InterfaceMeta in shm
            uint32_t        max_records;
            uint32_t        record_size;
            Role            role;
            uint8_t         next_counter;       // meaningful when role == Sender
            uint8_t         expected_counter;   // meaningful when role == Receiver
            uint64_t        last_seen_session_id; // for Receiver roles: detect sender restart
        };

       ShmRegion                    shm_;
       std::vector<InterfaceState>  interfaces_;
       uint32_t                     count_;
   };

   } // namespace lpipe
   ```

2. Constructor implementation:

    **Step A — Determine shm mode:**
    ```cpp
    // Precondition: exactly one process in the system must claim Role::Sender
    // for interface 0. If count > 0 and configs[0].role != Role::Sender for this
    // Endpoint AND the shm does not already exist, throw or assert — both processes
    // using OpenOnly would retry forever. (Addresses R1#m1)
    bool is_creator = (count > 0 && configs[0].role == Role::Sender);
    bool created_fresh = false;

    if (is_creator) {
        shm_ = ShmRegion(shm_name, kTotalShmSize, ShmRegion::Mode::CreateOrOpen, &created_fresh);
    } else {
        shm_ = ShmRegion(shm_name, kTotalShmSize, ShmRegion::Mode::OpenOnly);
    }
    ```

    **Step B — On fresh create (`created_fresh == true`):**
    - Use **placement-new** to initialize `ShmHeader` at `shm_.data()`:
      ```cpp
      new (shm_.data()) ShmHeader{
          LPIPE_MAGIC, LPIPE_VERSION, count,
          0,                                // initialized = 0 (creating)
          kTotalShmSize,
          static_cast<uint32_t>(getpid()),  // creator_pid
          {}                                 // _reserved zeroed
      };
      ```
    - For each interface `i` in `[0, count)`:
      - Write `InterfaceDesc` at the pre-computed offset (from `kOffset_*_buffer`/`kOffset_*_meta` constants). Fill in `name` (null-terminated: `strncpy(desc.name, configs[i].def.name, 63); desc.name[63] = '\0';`), `max_records`, `record_size`, `buffer_offset`, `meta_offset`.
      - Use **placement-new** for `InterfaceMeta` at `meta_offset`:
        ```cpp
        new (meta_ptr) InterfaceMeta{};
        // write_index=0, read_index=0, session_id=0 (will be set per-interface below),
        // sender_pid=0 (will be set per-interface below), next_counter=0
        ```
      - **Only zero the data slots** (buffer from `buffer_offset` for `record_size * max_records` bytes). Never `memset` the entire region.
    - After all descriptors and metadata are written, **set the initialized flag** with a release-store:
      ```cpp
      reinterpret_cast<ShmHeader*>(shm_.data())->initialized = 1;
      std::atomic_thread_fence(std::memory_order_release);
      ```
      This addresses R1#M2 — the opener spin-waits for `initialized == 1` before validating descriptors.

    **Step C — On resume (`created_fresh == false`, shm already exists):**
    - Read existing `ShmHeader` from `shm_.data()`.
    - **Spin-wait for initialization**: If this Endpoint is the opener (role of itf0 is Receiver), loop reading `ShmHeader.initialized` with `std::memory_order_acquire` until it equals 1. If it stays 0 for too long (e.g., 5 seconds), throw `std::runtime_error("shm initialization timeout")`. This prevents reading partially-initialized descriptors. (Addresses R1#M2)
    - For the creator (role of itf0 is Sender): `initialized` must already be 1 from the prior session; validate this.
    - Validate `magic == LPIPE_MAGIC` and `version == LPIPE_VERSION`. Throw `std::runtime_error` on mismatch.
    - Validate `interface_count == count`. Throw on mismatch.
    - **Do NOT zero any memory.** Unread records from previous sessions must be preserved.
    - **Both creator AND opener**: validate each `InterfaceDesc` against `configs[i].def` (compare `name`, `max_records`, `record_size`). Throw `std::runtime_error("LayoutMismatch: ...")` on mismatch. (Addresses R1#m4 — creator resume now validates descriptors too)

   **Step D — Per-interface sender/receiver initialization:**
   For each interface `i` in `[0, count)`:
   - Read `InterfaceDesc` from shm to get `buffer_offset` and `meta_offset`.
   - Compute pointers: `buffer_base = static_cast<uint8_t*>(shm_.data()) + buffer_offset`; `meta = reinterpret_cast<InterfaceMeta*>(static_cast<uint8_t*>(shm_.data()) + meta_offset)`.
   - Create `InterfaceState` with `max_records = configs[i].def.max_records`, `record_size = configs[i].def.record_size`, `role = configs[i].role`.

   - **If role == Sender:**
     - Acquire byte-range fcntl lock:
       ```cpp
       if (!shm_.acquire_byte_range_lock(
               static_cast<off_t>(meta_offset),
               static_cast<off_t>(sizeof(InterfaceMeta)))) {
           throw std::runtime_error("ShmLockFailed: another process is sender for interface " + name);
       }
       ```
      - Write `sender_pid = getpid()`: `meta->sender_pid.store(getpid(), std::memory_order_release)`.
      - Handle `session_id`:
        - Read current: `uint64_t cur_session = meta->session_id.load(std::memory_order_acquire);`
        - New session: `uint64_t new_session = (created_fresh ? 1 : cur_session + 1);`
        - Write: `meta->session_id.store(new_session, std::memory_order_release);`
      - Initialize counter:
        - **Always reset to 0 on claiming sender role**: `state.next_counter = 0;` (Addresses R1#C2 — counter sequence is session-local, not resumed from persisted value. The first record of the new session gets counter=1.)
        - Also reset shm copy: `meta->next_counter = 0;`

    - **If role == Receiver:**
      - `state.expected_counter = 0;`  (Addresses R1#C1 — initialized to 0 so first pop increments to 1, matching first record's counter 1)
      - `state.last_seen_session_id = meta->session_id.load(std::memory_order_acquire);`

    - Store `state` in `interfaces_` vector.

3. `write<T>(index, data)` implementation:
    ```cpp
    template<typename T>
    Error Endpoint::write(uint32_t index, const T& data) {
        if (index >= count_)
            throw std::out_of_range("interface index out of bounds");

        auto& state = interfaces_[index];
        // Optionally assert(state.role == Role::Sender) in debug builds

        TypedCircularBuffer<T> buffer(state.buffer_base, state.meta,
                                       state.max_records, state.record_size);
        // try_push already persists next_counter to meta->next_counter before
        // the release fence (see iteration-1 R1#M3 fix). No additional persist needed here.
        return buffer.try_push(data, state.next_counter);
    }
    ```

4. `read<T>(index, data, ...)` implementation:
    ```cpp
    template<typename T>
    Error Endpoint::read(uint32_t index, T& data,
                          uint64_t* out_timestamp_ns, uint8_t* out_counter) {
        if (index >= count_)
            throw std::out_of_range("interface index out of bounds");

        auto& state = interfaces_[index];

        // Detect sender restart: check per-interface session_id with acquire
        uint64_t current_session = state.meta->session_id.load(std::memory_order_acquire);
        if (current_session != state.last_seen_session_id) {
            // Sender restarted — reset expected counter for THIS interface only.
            // Counter sequence is session-local; new session starts at counter=1,
            // so receiver resets to 0 (next pop increments to 1). (R1#C2 fix)
            state.expected_counter = 0;
            state.last_seen_session_id = current_session;
        }

        TypedCircularBuffer<T> buffer(state.buffer_base, state.meta,
                                       state.max_records, state.record_size);
        return buffer.try_pop(data, state.expected_counter,
                               out_timestamp_ns, out_counter);
    }
    ```

    **Note:** Template method bodies for `write<T>` and `read<T>` MUST be placed in the header (`endpoint.hpp`) or in an `endpoint_inl.hpp` included at the bottom of `endpoint.hpp`, so they can be instantiated with user-defined generated types from other translation units. (Addresses R1#m3) Non-template helper code (constructor, destructor, `role()`, `count()`) can reside in `src/endpoint.cpp`.

5. Destructor:
   - `ShmRegion` destructor handles unmap, close (releases byte-range locks), and optional unlink.
   - No additional cleanup needed.

### Step 4.2: Update CMake (`src/CMakeLists.txt`)

1. Replace `sender.cpp` and `receiver.cpp` with `endpoint.cpp` in the `lpipe_core` library.
2. No additional link dependencies needed.

### Step 4.3: Write integration test (`tests/test_integration.cpp`)

1. Define a JSON config with at least **3 interfaces** (itf0, itf1, itf2) to test mixed roles.

2. Use `fork()` to create a child process.

3. Define a timeout mechanism:
   - Parent sets up an `alarm(10)` or uses `sigaction` with `SIGALRM` to limit test duration to 10 seconds.
   - Alternative: use `waitpid(pid, &status, WNOHANG)` in a loop with a deadline (timestamps from `clock_gettime`).

4. **Per-interface role assignment** (example with 3 interfaces):
   ```
   Interface   | Process A (parent) | Process B (child)
   ------------|-------------------|-------------------
   itf0        | Sender             | Receiver
   itf1        | Receiver           | Sender
   itf2        | Sender             | Receiver
   ```

5. **Parent (Endpoint A)**:
   - ROLE ARRAY: `{ {def0, Sender}, {def1, Receiver}, {def2, Sender} }`
   - Create `Endpoint` with `kAllInterfaceDefs` and role array, `/lpipe_test_int`.
   - Since role[0] == Sender → this Endpoint creates the shm.
   - Write N records (e.g., 100) on itf0 and itf2 (sender roles).
   - Read N records from itf1 (receiver role) — these are sent by Process B.
   - Wait for child to complete (with timeout).

6. **Child (Endpoint B)**:
   - ROLE ARRAY: `{ {def0, Receiver}, {def1, Sender}, {def2, Receiver} }`
   - Create `Endpoint` with `kAllInterfaceDefs` and role array, `/lpipe_test_int`.
   - Since role[0] == Receiver → this Endpoint opens existing shm (retries until A creates it).
   - Write N records on itf1 (sender role).
   - Read N records from itf0 and itf2 (receiver roles).
   - Verify each record has the correct counter and data.
   - `_exit(0)` on success, `_exit(1)` on failure.

7. **Parent after child**: `waitpid()`, check exit status, assert success. If timeout expires, `kill(pid, SIGKILL)` and fail the test.

8. **Crash recovery test** (per interface):
   - Process A starts as sender of itf0, writes 10 records on itf0.
   - Kill Process A (`kill(pid_A, SIGKILL)`).
   - Start new Process A with same role config for itf0 (Sender).
    - Process B detects new `session_id` on itf0, resets `expected_counter` to 0 for itf0.
    - Process A resumes sending on itf0 (counter starts at 1 in new session); Process B reads unread records + new records with correct counter validation.
   - **Key verification**: Other interfaces (itf1, itf2) are unaffected by itf0's sender crash.

9. Add to `tests/CMakeLists.txt`:
   ```cmake
   add_lpipe_test(test_integration)
   ```

### Step 4.4: Write example applications (`examples/`)

1. `examples/endpoint_A_example.cpp`:
   - Include `lpipe_gen_all.hpp`, `lpipe/endpoint.hpp`
   - Define role array: sender of itf0 & itf2, receiver of itf1
   - Create `Endpoint`, write records on itf0 and itf2, read on itf1
   - Print status for each operation

2. `examples/endpoint_B_example.cpp`:
   - Include `lpipe_gen_all.hpp`, `lpipe/endpoint.hpp`
   - Define role array: receiver of itf0 & itf2, sender of itf1
   - Create `Endpoint`, read records on itf0 and itf2, write on itf1
   - Print status for each operation

3. `examples/CMakeLists.txt`:
   ```cmake
   add_executable(example_endpoint_A endpoint_A_example.cpp)
   target_link_libraries(example_endpoint_A PRIVATE lpipe_core)
   add_dependencies(example_endpoint_A generate_lpipe)

   add_executable(example_endpoint_B endpoint_B_example.cpp)
   target_link_libraries(example_endpoint_B PRIVATE lpipe_core)
   add_dependencies(example_endpoint_B generate_lpipe)
   ```

---

## Test Strategy

- Run integration test: `./tests/test_integration` (passes when both processes agree on data with per-interface roles)
- Verify timeout works: spawn a receiver-only Endpoint without any sender, confirm test fails after timeout (not infinite hang)
- Run endpoint A example in one terminal, endpoint B in another: verify records flow correctly in both directions
- **Crash recovery test**: start Endpoint A (sender of itf0), write 10 records on itf0, kill -9 Endpoint A, start new Endpoint A, verify Endpoint B can still read unread records from first session on itf0 and continues with new session. Also verify itf1 data flow is unaffected.
- **Per-interface sender exclusivity**: attempt to start two Endpoints both claiming Sender role on itf0; second must fail with `ShmLockFailed` on the byte-range lock for itf0
- **Cross-interface sender coexistence**: Endpoint A is sender of itf0, Endpoint B is sender of itf1 — both must succeed simultaneously (different byte-range locks)
- Test error paths: receiver-only Endpoint starts before creator → should retry and eventually connect
- Test counter mismatch scenario: manually corrupt shared memory between runs
- Test bounds checking: call `write(999, data)` or `read(999, data)` — must throw `std::out_of_range`
- Test role violation: call `write()` on an interface where role is Receiver (should be caught by debug assertion or return error)
- Test per-interface session_id isolation: crash itf0 sender, verify itf1 receiver does NOT reset its expected_counter

---

## Acceptance Criteria

- [ ] `test_integration` passes reliably (no flaky failures)
- [ ] Process A writes N records on itf0/itf2, Process B reads all N with correct data
- [ ] Process B writes N records on itf1, Process A reads all N with correct data
- [ ] Counter validation works per interface: if a record is skipped, `CounterMismatch` is reported
- [ ] Buffer full/empty conditions are handled gracefully
- [ ] Opener Endpoint can open the region after creator Endpoint creates it (startup race handled with `initialized` flag spin-wait + retry)
- [ ] **Crash recovery**: after sender of itf0 is kill -9 + restarted, unread records on itf0 are preserved and counter sequence starts fresh at 1 for the new session. Receiver resets expected_counter to 0 on session_id change.
- [ ] **Per-interface crash isolation**: crashing sender of itf0 does NOT affect counter tracking on itf1 or itf2
- [ ] **Sender exclusivity**: second Endpoint with Sender role on same interface is denied (byte-range fcntl lock)
- [ ] **Cross-interface sender coexistence**: two Endpoints with Sender roles on different interfaces succeed simultaneously
- [ ] **Bounds checking**: out-of-range interface index throws `std::out_of_range`
- [ ] **Layout validation**: Endpoint with mismatched config throws `LayoutMismatch` (both opener AND creator-resume paths)
- [ ] **Startup race protection**: opener spin-waits for `ShmHeader.initialized == 1` before validating descriptors
- [ ] Integration test does not hang indefinitely (timeout works)
- [ ] Both example programs compile and run correctly
- [ ] Shared memory is cleaned up after both processes exit (no stale `/dev/shm/lpipe_*`)
