# Architecture Review Findings — lpipe Endpoint Model

**Review date:** 2026-05-05
**Documents reviewed:** `architecture.md`, `README.md`, `implementation-plan.md`, `iteration-1.md` through `iteration-5.md`, `ideas.md`
**Focus:** Consistency of the Endpoint-based multi-sender model, data-structure correctness, synchronization protocol, and crash-recovery semantics.

---

## Critical

### C1. First-record counter mismatch: `expected_counter` initialization contradicts read-protocol increment order

**Location:** `architecture.md` §5.5 (line 246), §7.2 (line 531); `iteration-1.md` Step 1.5 (line 215), Step 1.3 (line 100)

**Description:** The write protocol stores `record_counter = 1` for the first record (`next_counter` starts at 0, is incremented, then stored). The read protocol increments `expected_counter` **before** validation:
```cpp
expected_counter = (expected_counter + 1) & 0xFF;
if (hdr->record_counter != expected_counter) return CounterMismatch;
```
Yet `expected_counter` is explicitly initialized to **1** and test 8 in `iteration-1.md` claims it "matches the first record." With the code as written, the first read turns `expected_counter` into **2** and compares it against record counter **1**, guaranteeing `CounterMismatch` on every first record.

**Suggested fix:**
- Option A (preferred): Initialize `expected_counter` to **0** in all tables, test descriptions, and `Endpoint`/`TypedCircularBuffer` documentation. The increment-then-compare logic then correctly expects 1 for the first record.
- Option B: Keep initialization at 1 but change the read protocol to compare `hdr->record_counter != ((expected_counter + 1) & 0xFF)` and only update `expected_counter = hdr->record_counter` on success.

---

### C2. Crash-recovery counter reset is broken: receiver resets to 1 while sender resumes from persisted `next_counter`

**Location:** `architecture.md` §7.3 step 2 (line 552); `iteration-4.md` `read()` implementation (lines 226–229)

**Description:** On sender restart, the sender reads the persisted `InterfaceMeta.next_counter` and continues the sequence (e.g., if `next_counter` was 5, the first new record is 6). The receiver, however, resets `expected_counter` to **1** upon detecting a `session_id` change. This guarantees a `CounterMismatch` on the first new record after every sender restart, making crash recovery non-functional.

The architecture even admits this in §7.3 step 2 with the parenthetical: *"(the sender's first record after restart has counter = 1 + persisted_next_counter, modulo 256)"* — yet still instructs the receiver to reset to 1.

**Suggested fix:**
- If counter persistence across restarts is desired (as documented), the receiver should set:
  ```cpp
  state.expected_counter = state.meta->next_counter;
  ```
  on `session_id` change. The next read will increment to `next_counter + 1`, exactly matching the sender's first post-restart record.
- Align this with **C1** by initializing `expected_counter` to 0 on fresh open (same as fresh `next_counter`). Then resetting to `meta->next_counter` works for both fresh start and restart.

---

## Major

### M1. Component diagram arrow directions for itf0 and itf2 are reversed

**Location:** `architecture.md` §3, lines 34–36 (known issue from user)

**Description:**
```
itf0: Sender ◄─────────┼──┼── itf0: Receiver
itf2: Sender ◄─────────┼──┼── itf2: Receiver
```
For these interfaces, Process A is the Sender and Process B is the Receiver. Data should flow **from Sender to Receiver** (A → B). The arrows currently point toward Process A (B → A), which is backwards. For itf1, Process B is Sender and Process A is Receiver, so the `◄` pointing left is correct.

**Suggested fix:** Change the arrows for itf0 and itf2 to `►` (pointing right), or use a symmetric notation such as `A ──► B` that makes the direction unambiguous.

---

### M2. Startup race between shm creator and opener: receiver may throw `LayoutMismatch` on partially initialized segment

**Location:** `architecture.md` §5.3; `iteration-4.md` Step 4.1 Step C (line 161)

**Description:** The sender of itf0 creates the shm, `ftruncate`s it, `mmap`s it, writes `ShmHeader`, then writes `InterfaceDesc` entries and `InterfaceMeta` objects. The receiver of itf0 uses `OpenOnly`, which retries with backoff if the shm file does not exist. However, once the file exists, the receiver immediately `mmap`s and validates `InterfaceDesc` entries against its local config. If the creator has written the header but not yet finished writing all descriptors (a narrow but real race window), the receiver reads zeros or partial data and throws `LayoutMismatch`. There is no retry loop for `LayoutMismatch`, so the test or application fails even though the creator is still healthy.

**Suggested fix:**
- Add an `initialization_complete` flag (e.g., a `uint32_t` at a fixed offset in `ShmHeader` set to a magic value after all descriptors are written) that the opener polls before validating descriptors.
- OR: Have the opener treat `LayoutMismatch` during the first N seconds as transient and retry with backoff, similar to `OpenOnly` on `ENOENT`.

---

### M3. `next_counter` persistence in `InterfaceMeta` occurs **after** `write_index` release store

**Location:** `architecture.md` §5.4 (line 240); `iteration-1.md` Step 1.5 try_push (line 212–213)

**Description:** The write protocol currently stores `meta_->next_counter` **after** the release store of `write_index`:
```cpp
meta_->write_index.store(write_index + 1, std::memory_order_release);
meta_->next_counter = next_counter;   // after release
```
If the sender crashes between the two stores, the record is already visible to the receiver (write_index advanced) but `next_counter` is stale in shared memory. On restart, the sender resumes from the stale value and may reuse a counter, causing a `CounterMismatch` when the receiver eventually reads the new record.

**Suggested fix:** Move the non-atomic store to `meta_->next_counter` **before** the `atomic_thread_fence(memory_order_release)` (or at least before the `write_index` release store). The release fence then orders the `next_counter` store before the index update, minimizing the window in which the counter is stale.

---

### M4. Non-atomic `session_id` and `sender_pid` can cause stale reads and missed sender-restart detection

**Location:** `architecture.md` §6.1 `InterfaceMeta` definition (lines 362–369); `iteration-4.md` `read()` (lines 225–229)

**Description:** `session_id` (`uint64_t`) and `sender_pid` (`uint32_t`) are plain (non-atomic) members of `InterfaceMeta`. The receiver reads `session_id` on every `read()` call **before** calling `try_pop` (which acquire-loads `write_index`). Because there is no acquire-release pairing on `session_id` itself, the compiler and CPU are free to reorder the plain load of `session_id` with respect to the acquire load of `write_index`. A receiver could therefore:
1. See an old `session_id`.
2. Acquire-load `write_index`, see a new record written by the restarted sender.
3. Process the new record with the old `expected_counter`, yielding `CounterMismatch`.

**Suggested fix:**
- Change `session_id` to `std::atomic<uint64_t>` and load it with `memory_order_acquire` **after** the acquire load of `write_index` inside `try_pop` (or inside `Endpoint::read` after the `write_index` acquire).
- Change `sender_pid` to `std::atomic<uint32_t>` for the same reason (other processes may read it for debugging or conflict detection).
- On the sender side, store both with `memory_order_release` while holding the byte-range `fcntl` lock.
- Verify that `sizeof(InterfaceMeta)` remains 64 bytes after these changes (on x86-64 and ARMv8, `std::atomic<uint64_t>` and `std::atomic<uint32_t>` are the same size as their plain counterparts).

---

## Minor

### m1. No validation that at least one endpoint claims `Sender` role for interface 0

**Location:** `architecture.md` §5.3; `iteration-4.md` Step 4.1

**Description:** The rule "sender of the first interface creates shm" implicitly requires that exactly one process in the system claims `Sender` for interface 0. If both processes claim `Receiver` for interface 0, both use `OpenOnly` and will retry forever. The architecture and iteration plans do not explicitly state this precondition or define an error behavior.

**Suggested fix:** Add an explicit precondition note in `architecture.md` §5.3 and `iteration-4.md`: "Valid endpoint configurations MUST designate exactly one process as `Sender` for interface index 0." The `Endpoint` constructor could assert or throw `InvalidArg` if `configs[0].role != Role::Sender` and the shm does not already exist.

---

### m2. `ShmRegion` `OpenOnly` path does not validate actual file size before `mmap`

**Location:** `iteration-1.md` Step 1.4 (line 181)

**Description:** The opener `mmap`s the shm with the compile-time `kTotalShmSize`. If the creator used a different config (or the segment is corrupt/truncated), the actual file size may be smaller. Accessing pages beyond the file size causes `SIGBUS`. The constructor does not `fstat` the fd to verify the size first.

**Suggested fix:** In `ShmRegion` `OpenOnly` mode, call `fstat(fd_, &st)` and verify `st.st_size >= size` before `mmap`. If not, throw `std::runtime_error` with a clear message.

---

### m3. Template `write<T>` / `read<T>` must be defined in the header, conflicting with `endpoint.cpp`

**Location:** `architecture.md` §6.2 (lines 427–436); `iteration-4.md` Step 4.1 (lines 193–236)

**Description:** `Endpoint::write` and `Endpoint::read` are templates. If their implementations are placed in `src/endpoint.cpp`, they cannot be instantiated with user-defined generated types from other translation units unless every possible type is explicitly instantiated (which is impossible because types are project-specific). The architecture shows declarations in `endpoint.hpp` but does not state where the template bodies live.

**Suggested fix:** State explicitly in `architecture.md` §6.2 and `iteration-4.md` that the template method bodies must be inline in `endpoint.hpp` (or in an `endpoint_inl.hpp` included at the bottom of `endpoint.hpp`). Non-template helper code can remain in `endpoint.cpp`.

---

### m4. Creator-on-resume does not validate `InterfaceDesc` entries

**Location:** `iteration-4.md` Step 4.1 Step C (lines 156–161)

**Description:** When the creator (sender of itf0) restarts and the shm already exists, it validates `ShmHeader` but does **not** validate `InterfaceDesc` entries. If the shm was corrupted or recreated with a different config, the creator will silently use invalid descriptors, leading to undefined behavior. The opener (receiver of itf0) is required to validate descriptors, but the creator is not.

**Suggested fix:** In the creator's resume path, add the same descriptor validation that the opener performs. If descriptors do not match `configs[i].def`, throw `LayoutMismatch`.

---

### m5. `InterfaceState` union is unnecessarily complex

**Location:** `architecture.md` §6.2 (lines 450–455); `iteration-4.md` (lines 105–111)

**Description:**
```cpp
union {
    uint8_t next_counter;       // valid if role == Sender
    struct {
        uint8_t expected_counter; // valid if role == Receiver
    };
};
```
A union of a scalar and an anonymous struct containing the same scalar type adds no value and is less readable than two separate members.

**Suggested fix:** Replace with two plainly named members:
```cpp
uint8_t next_counter;       // meaningful when role == Sender
uint8_t expected_counter;   // meaningful when role == Receiver
```
Since only one is used per interface, the extra byte is not a concern (the struct is not packed anyway).

---

## Suggestions

### S1. Add explicit page-boundary padding option for descriptor-to-data transition

**Location:** `architecture.md` §4 (line 138); `iteration-3.md` Step 3.2 point 7

**Description:** The architecture diagram shows `(padding to page boundary if needed)` between the descriptor table and the first interface data region, but the Python layout algorithm in `iteration-3.md` does not compute any such padding. The omission is harmless for correctness (64-byte cache-line alignment is sufficient), but if the intent was to eliminate page-level false sharing between descriptors and hot data, the generator should optionally emit it.

**Suggested fix:** Document in `architecture.md` that the padding is optional and not implemented in the generator, or add a `align_up(size, PAGE_SIZE)` step before the first buffer offset in `compute_layout_offsets`.

---

### S2. Document `creator_pid` staleness after creator crash

**Location:** `architecture.md` §4 Design Rationale (line 173)

**Description:** `creator_pid` is written once on fresh creation and never updated. After the creator crashes and restarts, `creator_pid` points to a dead PID. This is noted as "debugging and ownership tracking," but a reader might assume it identifies the current creator.

**Suggested fix:** Add a sentence in `architecture.md` clarifying that `creator_pid` is historical and may be stale after restart; it must not be used for liveness checks.

---

### S3. `name` field in `InterfaceDesc` lacks explicit null-termination guarantee

**Location:** `architecture.md` §4 (line 128); `iteration-4.md` Step 4.1

**Description:** `InterfaceDesc.name` is `char name[64]`. The validation enforces `len(name) <= 63`, leaving room for a null terminator, but the architecture does not explicitly state that the generator or `Endpoint` must null-terminate the name when writing it to shm.

**Suggested fix:** Explicitly state that `InterfaceDesc.name` is null-terminated and that the generator/Endpoint must use `strncpy(name, src, 63)` followed by `name[63] = '\0'`.

---

## Summary Table

| # | Severity | File(s) | Topic |
|---|----------|---------|-------|
| C1 | Critical | `architecture.md`, `iteration-1.md` | Counter init vs. read-protocol mismatch |
| C2 | Critical | `architecture.md`, `iteration-4.md` | Crash-recovery receiver reset wrong |
| M1 | Major | `architecture.md` §3 | Diagram arrow directions |
| M2 | Major | `architecture.md` §5.3, `iteration-4.md` | Startup race on partial init |
| M3 | Major | `architecture.md` §5.4, `iteration-1.md` | `next_counter` persisted too late |
| M4 | Major | `architecture.md` §6.1, `iteration-4.md` | Non-atomic `session_id` / `sender_pid` |
| m1 | Minor | `architecture.md` §5.3, `iteration-4.md` | Missing Sender-on-itf0 precondition |
| m2 | Minor | `iteration-1.md` | `OpenOnly` size validation before `mmap` |
| m3 | Minor | `architecture.md` §6.2, `iteration-4.md` | Template body file placement |
| m4 | Minor | `iteration-4.md` | Creator resume missing desc validation |
| m5 | Minor | `architecture.md` §6.2, `iteration-4.md` | `InterfaceState` union readability |
| S1 | Suggestion | `architecture.md`, `iteration-3.md` | Page padding in layout algorithm |
| S2 | Suggestion | `architecture.md` §4 | `creator_pid` staleness note |
| S3 | Suggestion | `architecture.md` §4, `iteration-4.md` | Null-termination guarantee for `name` |
