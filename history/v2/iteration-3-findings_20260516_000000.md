# Iteration 3 Findings — 2026-05-16 Review

## Critical

### C1. Owner reading own data while a Reader is also reading violates SPSC invariant (§3.3, §3.4)
**Section**: §3.3 (Endpoint class changes), §3.4 (Constructor changes)
**Issue**: The architecture (§5.6) and iteration-3 plan state that the Owner can also read its own data. The `read()` method has no role check — it's valid for both Owner and Reader. However, if both the Owner and a Reader are polling the same interface's ring buffer, both would advance `read_index`, causing data loss or double-read. The SPSC protocol requires exactly one consumer for `read_index`. The plan doesn't include any mechanism to prevent this concurrent access pattern.
**Recommendation**: Either (a) document that Owner-read must only be used when no Reader is active on that interface, (b) provide a separate read mechanism for the Owner that doesn't advance `read_index` (i.e., a peek/thumbnail operation), or (c) remove Owner-read functionality entirely and clarify the comment in the header file. The current code's header file (endpoint.hpp line 93) says "Only valid if this endpoint's role for this interface is Receiver" which is v1 behavior; v2 proposes removing this role check for read().

### C2. Config-level fcntl lock semantics on Linux tmpfs (§3.4, step 4)
**Section**: §3.4, point 4
**Issue**: The plan specifies a config-level fcntl lock on `ShmHeader` range `[0, 64)`. The `shm_.acquire_byte_range_lock(0, sizeof(ShmHeader))` call uses the existing `ShmRegion::acquire_byte_range_lock()` method. On Linux, POSIX shared memory objects (`shm_open`) are backed by `tmpfs`, and `fcntl` advisory locks on `tmpfs` may not work correctly on all kernel versions. The current code already uses `fcntl` locks (for per-interface locking), so this is an existing issue, not a regression. However, switching from per-interface locks to a single config-level lock makes the reliability of this lock more critical — if the lock doesn't work, there's no fallback to prevent duplicate Owners.
**Severity**: Critical because a broken fcntl lock means the duplicate-Owner protection is nonexistent, and no other mechanism (e.g., `owner_pid` checking) is implemented for this purpose.

### C3. `InterfaceState` fields are not atomic — potential data race on `expected_counter` and `last_seen_session_id` (§3.3)
**Section**: §3.3, `InterfaceState` struct
**Issue**: In the v2 `InterfaceState`, `next_counter` and `expected_counter` are plain `uint8_t` fields. Since `read()` and `write()` are called from potentially different threads (Owner writes, Owner reads, or Reader reads), the `expected_counter` field in `read()` is modified on each call. If the same `Endpoint` is used from multiple threads (even just the Owner reading from multiple threads), there's a data race on `expected_counter`. The v1 code has the same issue (it's an internal counter, and the SPSC protocol assumes single-threaded read/write per interface). However, since the plan adds "Owner can also read" and the `expected_counter` is modified in `read()`, if the Owner thread calls `write()` and `read()` on different interfaces from different threads, there's no issue. But if two threads call `read()` on the same `InterfaceState`, there's a data race. The plan should document that `Endpoint` is not thread-safe and all operations on a single `Endpoint` must be from one thread (or externally synchronized).

## Major

### M1. `read()` method session detection logic differs between Owner and Reader (§3.3)
**Section**: §3.3, read() method
**Issue**: The v2 read() method checks `session_id` change to detect Owner restart:
```cpp
if (current_session != state.last_seen_session_id) {
    state.expected_counter = 0;
    state.last_seen_session_id = current_session;
}
```
This logic uses `UINT64_MAX` as a sentinel for "not yet initialized" (first read). For a Reader, this works: on first read, `last_seen_session_id == UINT64_MAX`, so it captures the current session. For the Owner reading its own data, `UINT64_MAX` initialization means the Owner would also try to detect its own session changes, but since the Owner is the one that set the session_id, it would always match — unless the Owner was restarted. In that case, the Owner's `last_seen_session_id` would be `UINT64_MAX` (from a new Endpoint construction), and the session_id in shared memory would be incremented by the new Owner. This would trigger the reset logic, which is correct. However, the Owner's `last_seen_session_id` field is initialized in the constructor based on role. The plan says:
- **Owner**: `next_counter = 0` (write side), but what about `expected_counter` and `last_seen_session_id`?
- **Reader**: `expected_counter = 0`, `last_seen_session_id = UINT64_MAX`

The plan (line 249) says "Owner: For all interfaces, set `next_counter = 0`, increment `session_id` on resume" but doesn't explicitly say what `expected_counter` and `last_seen_session_id` should be for the Owner. If the Owner reads, it needs these fields initialized too. The `InterfaceState` struct has both `next_counter` (Owner write) and `expected_counter` (read) and `last_seen_session_id` (read). The Owner needs `expected_counter = 0` and `last_seen_session_id = UINT64_MAX` as well for its read path.

**Severity**: Major — if `expected_counter` and `last_seen_session_id` are not initialized for the Owner, reading from the Owner will use uninitialized memory.

### M2. `write()` asserts on role check but `read()` doesn't — asymmetry (§3.3)
**Section**: §3.3, write() and read() methods
**Issue**: The plan shows:
- `write()`: checks `role_ != Role::Owner` and returns `Error::AccessDenied`
- `read()`: no role check at all (valid for both Owner and Reader)

This asymmetry is intentional (Owner can read). However, the v1 code has an `assert(state.role == Role::Sender)` in `write()` and `assert(state.role == Role::Receiver)` in `read()`. The plan replaces the write() assert with a runtime error but doesn't address whether read() should have any safety check. In v2, since there's only one role per endpoint, calling read() on an Owner is valid. But there's no check to prevent calling write() on an Owner followed by read() on the same interface from a different thread — which is the data race identified in C3.

### M3. `role()` method signature change removes index parameter (§3.6)
**Section**: §3.6
**Issue**: The v1 code has `Role Endpoint::role(uint32_t index) const` (with bounds checking). The v2 plan changes this to `Role Endpoint::role() const noexcept` (no index, returns single role). This is correct for the service-oriented model. However, any existing code that calls `role(0)` or `role(i)` will break. The existing tests (test_integration.cpp lines 741-749) call `ep.role(0)`, `ep.role(1)`, etc. This will need updating, which is covered in Iteration 5 but should be noted as a compile-breaking change.

### M4. ShmHeader version number not bumped (§3.1)
**Section**: §3.1
**Issue**: The plan renames `creator_pid` to `owner_pid` in `ShmHeader` and changes `InterfaceMeta` layout by removing `sender_pid` and `next_counter`. These are binary-incompatible changes. However, `LPIPE_VERSION` remains `1`. If a v1 Reader opens a v2 shared memory segment (or vice versa), the version check in `endpoint.cpp` will pass (both check for `version == 1`) but the layout interpretation will be wrong. The version should be bumped to `2` to prevent cross-version compatibility issues.
**Severity**: Major — this is a silent data corruption risk.

### M5. `ShmRegion::Mode::CreateOrOpen` semantics edge case (§3.4, point 3)
**Section**: §3.4
**Issue**: The plan says Owner uses `CreateOrOpen` and Reader uses `OpenOnly`. In the current `ShmRegion` implementation, `CreateOrOpen` first tries `CreateOnly` (O_CREAT | O_EXCL | O_RDWR), and if that fails with EEXIST, falls back to `OpenOnly` (O_RDWR). When falling back to OpenOnly, the `ShmRegion` sets `should_unlink_ = false` (line 125 of shm.cpp). This means a resuming Owner (crash recovery) will NOT unlink the shared memory on destruction because `should_unlink_` is false. But the original creator (fresh create) sets `should_unlink_ = true`. This is correct behavior but should be documented: the first process to create a config's shm is the only one that will unlink it, even if the Owner process restarts and re-opens it.

## Minor

### m1. `AccessDenied` vs `InvalidArg` for Reader writing (line 68)
**Section**: §3.3
**Issue**: The plan says `write()` on a Reader returns `Error::AccessDenied`. Architecture §6.2 initially says `Error::InvalidArg` but then corrects itself in the error handling section to `AccessDenied`. The plan is consistent with §11 but the inconsistency in §6.2 should be fixed there.

### m2. `next_counter` initialization on Owner restart (line 248)
**Issue**: "increment `session_id` on resume" — but the plan also says `next_counter = 0` for Owner initialization. On a fresh create (first Owner), `session_id` is set to 1 in the shared memory. On resume (crash recovery), `session_id` is incremented by 1 via atomic fetch-add. The `next_counter` is always reset to 0 on both fresh create and resume. This is consistent.

### m3. `LPIPE_NO_FCNTL_LOCK` guard scope change (§3.7)
**Section**: §3.7
**Issue**: The plan says the `#ifndef LPIPE_NO_FCNTL_LOCK` guard now wraps a single config-level lock instead of per-interface locks. The current code has this guard inside a per-interface loop. The v2 code should move it outside the loop. This is correctly described but should ensure the guard is applied to the entire `if (is_owner)` block's lock acquisition, not inside the per-interface loop.

### m4. Constructor `bool is_owner` variable name (line 218)
**Section**: §3.4, point 2
**Issue**: The plan shows:
```cpp
bool is_owner = (role_ == Role::Owner);
```
But the current code uses `is_creator` (line 56 of endpoint.cpp). The rename to `is_owner` is consistent with the role rename but should be noted as a mechanical change.