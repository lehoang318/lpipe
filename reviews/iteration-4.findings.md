# Iteration 4 Review Findings

**Reviewer:** Code Reviewer  
**Date:** 2026-05-05  
**Files reviewed:** `include/lpipe/endpoint.hpp`, `src/endpoint.cpp`, `tests/test_integration.cpp`, `examples/endpoint_A_example.cpp`, `examples/endpoint_B_example.cpp`, `examples/CMakeLists.txt`, `include/lpipe/shm.hpp`, `src/CMakeLists.txt`, `tests/CMakeLists.txt`  
**Reference:** `iteration-4.md`, `architecture.md`

---

## 1. `ShmHeader.initialized` is not atomic — data race on startup synchronization

**Severity:** Major  
**Location:** `include/lpipe/common.hpp:25`, `src/endpoint.cpp:82-133`, `src/endpoint.cpp:147-156`

`ShmHeader.initialized` is declared as `uint32_t initialized;` (plain non-atomic). The creator sets it to 1 after a release fence (`endpoint.cpp:132-133`), and the opener spin-loops reading it (`endpoint.cpp:147`). Because the field is not `std::atomic<uint32_t>`, the plain reads/writes across processes constitute a data race under the C++ memory model. The acquire fence in the opener (`endpoint.cpp:148,156`) does not synchronize with a non-atomic store, so the compiler is free to reorder or optimize the spin loop in ways that break the startup race guarantee.

**Suggested fix:** Change `initialized` to `std::atomic<uint32_t>` in `ShmHeader`. Since `static_assert(std::atomic<uint32_t>::is_always_lock_free)` already passes, `sizeof(std::atomic<uint32_t>) == sizeof(uint32_t)`, preserving the `sizeof(ShmHeader) == 64` invariant. Update all accesses:
- Creator: `hdr->initialized.store(1, std::memory_order_release);` (remove the separate fence, or keep fence + relaxed store)
- Opener: `while (hdr->initialized.load(std::memory_order_acquire) != 1) { ... }`

---

## 2. `total_size` field is never validated on resume

**Severity:** Major  
**Location:** `src/endpoint.cpp:165-206`

When resuming an existing shared-memory segment (both creator-resume and opener paths), the constructor validates `magic`, `version`, and `interface_count`, but never checks `hdr->total_size` against the locally computed `total_size`. If the existing shm was created with a different size (e.g., from a previous run with a different config), the code could later access memory beyond the mapped region.

**Suggested fix:** After validating `interface_count`, add:
```cpp
if (hdr->total_size != total_size) {
    throw std::runtime_error("LayoutMismatch: total_size mismatch...");
}
```

---

## 3. `test_sender_exclusivity` has a race condition and may be flaky

**Severity:** Major  
**Location:** `tests/test_integration.cpp:446-498`

The test forks a child that also claims `Sender` on `itf0`, expecting the child to fail with `ShmLockFailed`. There is no synchronization ensuring the parent has created the shm and acquired the byte-range lock *before* the child attempts to do so. Depending on scheduler ordering, the child may run first, create the shm, acquire the lock, and succeed — causing the parent to fail instead. The test only checks the child's exit status, so it would fail in that scenario.

**Suggested fix:** Add a simple synchronization mechanism. For example, have the parent write a sentinel byte to a pipe or create a temporary file after constructing the `Endpoint`, and have the child spin-wait for that signal before attempting its `Endpoint` construction.

---

## 4. Receiver initializes `last_seen_session_id` to 0 instead of current session ID

**Severity:** Minor  
**Location:** `src/endpoint.cpp:266`

The spec (`iteration-4.md` Step D) says for Receiver roles: "Record last_seen_session_id = InterfaceMeta.session_id." The implementation sets `last_seen_session_id = 0` with a comment that the actual session ID "will be captured on the first read() call." This causes the first `read()` to always detect a "session change" and reset `expected_counter`, even when the sender has been stable. This is harmless but wastes a cycle and deviates from the documented behavior.

**Suggested fix:** Initialize with the current session ID:
```cpp
state.last_seen_session_id = state.meta->session_id.load(std::memory_order_acquire);
```
If the sender hasn't started yet, `session_id` will be 0 and the behavior matches the current code.

---

## 5. Crash recovery test does not verify counter sequence restart

**Severity:** Minor  
**Location:** `tests/test_integration.cpp:563-569`

`test_crash_recovery` verifies data values for new-session records (phase 2) but does **not** check the `record_counter` / `out_counter` value. A key acceptance criterion is: "counter sequence starts fresh at 1 for the new session." The test currently misses this verification.

**Suggested fix:** Check the counter in phase 2:
```cpp
if (c != static_cast<uint8_t>((i + 1) & 0xFF)) {
    fprintf(stderr, "RECV: phase2 counter mismatch...");
    _exit(...);
}
```

---

## 6. Tests may leak shared memory on failure

**Severity:** Minor  
**Location:** `tests/test_integration.cpp` (multiple tests)

Each test calls `cleanup_shm(shm_name)` at the end, but if the test throws an exception before reaching that line, the cleanup is skipped and a stale `/dev/shm/lpipe_test_*` segment remains. This violates the quality gate: "No stale shared memory leaks."

**Suggested fix:** Wrap the `Endpoint` lifetime and cleanup in a small RAII helper:
```cpp
struct ShmCleanup {
    const char* name;
    ~ShmCleanup() { if (name) shm_unlink(name); }
};
```
Or use a `try/catch` rethrow pattern.

---

## 7. `compute_total_size` and `compute_offsets` logic is duplicated

**Severity:** Minor  
**Location:** `src/endpoint.cpp:19-54`

`compute_total_size` and `compute_offsets` share nearly identical layout arithmetic. If one is modified in the future (e.g., alignment rules change) and the other is forgotten, they could diverge, leading to `total_size` mismatches or out-of-bounds offsets.

**Suggested fix:** Implement `compute_total_size` in terms of `compute_offsets` (or vice versa), or extract the common loop body into a shared helper.

---

## 8. Missing bounds validation for `buffer_offset` and `meta_offset`

**Severity:** Minor  
**Location:** `src/endpoint.cpp:219-224`

When reading `buffer_offset` and `meta_offset` from the on-disk `InterfaceDesc` during initialization (Step D), the code does not validate that these offsets lie within the mapped region. A corrupted or adversarial shm could set `meta_offset` to a value larger than `shm_.size()`, causing an immediate segfault on the subsequent `reinterpret_cast`.

**Suggested fix:** After computing pointers, assert:
```cpp
if (buf_off + buf_sz > shm_.size() || meta_off + sizeof(InterfaceMeta) > shm_.size()) {
    throw std::runtime_error("LayoutMismatch: interface offset out of bounds");
}
```

---

## 9. `write()` / `read()` do not assert role correctness in debug builds

**Severity:** Suggestion  
**Location:** `include/lpipe/endpoint.hpp:100-112`, `include/lpipe/endpoint.hpp:114-139`

The spec mentions: "Optionally assert(state.role == Role::Sender) in debug builds." Currently, calling `write()` on a Receiver interface or `read()` on a Sender interface will silently create a `TypedCircularBuffer` and attempt the operation, which may succeed (e.g., a Sender calling `read()` might see stale data) or produce confusing errors.

**Suggested fix:** Add a debug assertion:
```cpp
assert(state.role == Role::Sender && "write() called on non-Sender interface");
```
(and similarly for `read()`).

---

## 10. `test_basic_two_way` omits counter check for `itf2`

**Severity:** Suggestion  
**Location:** `tests/test_integration.cpp:224-238`

Child B validates counters for `itf0` but not for `itf2`. Adding the counter check improves coverage and catches subtle bugs in per-interface counter tracking.

**Suggested fix:** Add counter validation in the `itf2` read loop, matching the `itf0` loop pattern.

---

## Summary

| # | Severity | File | Issue |
|---|----------|------|-------|
| 1 | Major | `common.hpp`, `endpoint.cpp` | `initialized` not atomic — data race |
| 2 | Major | `endpoint.cpp` | `total_size` not validated on resume |
| 3 | Major | `test_integration.cpp` | `test_sender_exclusivity` racy / flaky |
| 4 | Minor | `endpoint.cpp` | Receiver `last_seen_session_id` init deviation |
| 5 | Minor | `test_integration.cpp` | Crash recovery missing counter verification |
| 6 | Minor | `test_integration.cpp` | Stale shm leak on test exception |
| 7 | Minor | `endpoint.cpp` | Duplicated offset/size computation |
| 8 | Minor | `endpoint.cpp` | Missing offset bounds validation |
| 9 | Suggestion | `endpoint.hpp` | No debug assert for role violation in write/read |
| 10 | Suggestion | `test_integration.cpp` | Missing counter check for itf2 in basic test |

**Overall Assessment:** The implementation is well-structured and closely follows the iteration plan. The constructor correctly handles shm creation vs. opening, placement-new initialization, per-interface fcntl locks, and counter/session state. Template methods are correctly placed in the header. The integration test covers the primary use cases well. The most important fixes are making `initialized` atomic (Major #1) and hardening the flaky exclusivity test (Major #3).
