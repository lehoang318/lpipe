# Iteration 1 Implementation Review

## Review Summary

| Category | Count |
|----------|-------|
| Critical | 1 |
| Major | 3 |
| Minor | 4 |

---

## Critical Issues

### C1. `CircularBuffer::Write()` loops forever instead of returning `Error::Busy`

**File:** `src/circular_buffer.cpp`, lines 51–73  
**Spec reference:** Iteration 1, Task 1.4, point 3

The specification states:

> `Write`: Same as `TryWrite` but call `sync::WaitUntilEmptyAndLock` with default `max_spins=100000`. If it returns false, return `Error::Busy`.

The current implementation uses an unbounded `for (;;)` loop with `sched_yield()`:

```cpp
Error CircularBuffer::Write(const void* user_data) {
    for (;;) {
        // ...
        if (sync::WaitUntilEmptyAndLock(&header->sync, 100000)) {
            // success path
        }
        sched_yield();  // retry forever
    }
}
```

**Impact:** Blocking write with no backpressure feedback. When the buffer is truly full (reader has died or is stuck), the writer hangs permanently with no recovery path. This contradicts the specification which requires a bounded spin with `Error::Busy` return.

**Fix:** Restructure to return `Error::Busy` when `WaitUntilEmptyAndLock` fails:
```cpp
Error CircularBuffer::Write(const void* user_data) {
    uint8_t* slot = data_ + static_cast<uint64_t>(write_index_) * record_size_;
    auto* header = reinterpret_cast<RecordHeader*>(slot);

    if (!sync::WaitUntilEmptyAndLock(&header->sync, 100000)) {
        return Error::Busy;
    }
    // ... copy, timestamp, counter, mark ready, advance index
    return Error::Ok;
}
```

---

## Major Issues

### M1. `GlobalHeader::data_offset` is set to `total_size`, not the start-of-data offset

**File:** `src/shm.cpp`, line 180  
**Spec reference:** GlobalHeader struct definition (line 79 of spec)

`CalculateLayout` receives `data_offset` by reference and advances it as interfaces are laid out:
```
data_offset starts = AlignUp(metadata_offset + num_defs * sizeof(InterfaceMetadata), kCacheLineSize)
After loop:         data_offset = total_size (end of last interface)
```

`Initialize` then writes `gh->data_offset = data_offset` at line 180 — but at this point `data_offset == total_size`, not the start of the data region. The per-interface offsets in `InterfaceMetadata::data_offset` are stored correctly (captured before advancing), so `FindInterface` works. However, any future code that reads `GlobalHeader::data_offset` expecting the first interface's data start will get a wrong value.

**Fix:** Capture the initial data offset before the loop:
```cpp
// In Initialize():
uint64_t initial_data_offset = /* capture from CalculateLayout or compute */;
gh->data_offset = initial_data_offset;  // not the mutated data_offset
```

One approach: pass two references or return the initial offset from `CalculateLayout`. Alternatively, store the `data_offsets[0]` value (which is correct) as `gh->data_offset` when `num_defs > 0`.

### M2. `Skip()` does not update `last_read_counter_`

**File:** `src/circular_buffer.cpp`, lines 134–142  
**Spec reference:** Task 1.4, point 6

The spec says:

> `Skip`: Mark the slot empty and advance read_index

The current implementation does exactly that — but it does **not** increment `last_read_counter_`. After `Skip()`, the next call to `TryRead()` will compute `expected = (last_read_counter_ + 1) & 0xFF`, but `last_read_counter_` now lags behind by one. Since the next slot's `record_counter` was set by the sender using the sender's own counter sequence, the expected/received counters will not match, causing a spurious `Error::Corrupted` return.

Note: The corruption-recovery path in `TryRead()` (line 93) correctly updates `last_read_counter_`:
```cpp
last_read_counter_ = expected;  // line 93
```

For consistency, `Skip()` should do the same:
```cpp
Error CircularBuffer::Skip() {
    uint8_t* slot = data_ + static_cast<uint64_t>(read_index_) * record_size_;
    auto* header = reinterpret_cast<RecordHeader*>(slot);
    sync::MarkEmpty(&header->sync);
    last_read_counter_ = (last_read_counter_ + 1) & 0xFF;  // <-- ADD THIS
    read_index_ = (read_index_ + 1) % max_records_;
    return Error::Ok;
}
```

### M3. `CircularBuffer::Read()` silently drops `Error::Corrupted` from `TryRead`

**File:** `src/circular_buffer.cpp`, lines 116–132

`Read()` calls `TryRead()` in a spin loop and returns `Error::Corrupted` immediately (line 123–124). The specification says:

> Spin on `TryRead` until it returns `Ok`, or until a local spin limit is reached (e.g., 100000 attempts), then return `Error::Busy`.

The specification does not mention forwarding `Corrupted`. However, `TryRead` already handles corruption recovery (marks slot empty, advances read_index, updates counter expectation) before returning `Corrupted`. So when `Read` receives `Corrupted`, the slot has *already been consumed and skipped*, and the reader state has been advanced to the next slot. Returning `Corrupted` to the caller at this point is misleading — the buffer state is now healthy for the *next* read.

**Impact:** The caller receives `Error::Corrupted` and may abort reading, even though the buffer is ready for the next record.

**Fix:** In the `Read` loop, treat `Error::Corrupted` the same as `Error::Busy` — continue spinning. The corruption has already been internally recovered:
```cpp
Error CircularBuffer::Read(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp) {
    for (uint32_t attempt = 0; attempt < 100000; ++attempt) {
        Error err = TryRead(user_data, out_counter, out_timestamp);
        if (err == Error::Ok) return Error::Ok;
        // Both Busy and Corrupted mean try again (corruption was already recovered)
        if (attempt % 1000 == 0) sched_yield();
    }
    return Error::Busy;
}
```

---

## Minor Issues

### m1. `sched_yield()` called on iteration 0 in spin loops

**File:** `src/sync.cpp`, lines 20 and 60

In both `Lock()` and `WaitUntilEmptyAndLock()`, the yield condition is:
```cpp
if (spin_count % 1000 == 0) { sched_yield(); }
```
When `spin_count == 0`, `0 % 1000 == 0` is true, so `sched_yield()` is called immediately on the first busy iteration. This is harmless but wasteful — yielding before any real spinning introduces an unnecessary context switch.

**Fix:** Start from `spin_count = 1` or check `spin_count > 0 && spin_count % 1000 == 0`.

### m2. Unused `#include <vector>` in test file

**File:** `tests/test_circular_buffer.cpp`, line 5

`<vector>` is included but never used. Remove it to avoid confusion and keep includes minimal.

### m3. `RecordHeader` padding zero-initialization is member-by-member

**File:** `src/shm.cpp`, lines 202–207

Each padding byte is individually zeroed:
```cpp
rh->padding[0] = 0;
rh->padding[1] = 0;
rh->padding[2] = 0;
```

While functionally correct, a simpler `std::memset(rh, 0, sizeof(RecordHeader))` would be equivalent and less verbose. The current approach is safe but mildly unconventional.

### m4. `InterfaceMetadata` has potential padding between fields

**File:** `include/lpipe/common.hpp`, lines 46–53

With natural alignment, the layout is:
```
offset 0:  name[64]     (64 bytes)
offset 64: max_records  (4 bytes)
offset 68: record_size  (4 bytes)
offset 72: data_offset  (8 bytes, padded from 68 → 72)
offset 80: user_struct_size (4 bytes)
offset 84: user_struct_offset_in_record (4 bytes)
Total: 88 bytes
```

The 4-byte pad between `record_size` and `data_offset` is compiler/AArch64 dependent. On some platforms `uint64_t` aligns to 4 bytes and there would be no padding. This is inherent to the struct definition with no `alignas` specification. While not a bug for same-architecture IPC, consider adding `static_assert(sizeof(InterfaceMetadata) == expected_size)` if the exact layout matters to future code generators. Not actionable for iteration 1.

---

## Things That Are Correct ✅

The following reviews of the spec's explicit requirements all check out:

| Requirement | Status |
|-------------|--------|
| `RecordHeader` field order: `tx_timestamp_ns` first → 16-byte layout | ✅ Correct (common.hpp:37-42) |
| `SharedMemory::Open` two-step mmap | ✅ Correct (shm.cpp:36-76) |
| `Unlink` is a static method | ✅ Correct (shm.hpp:14, shm.cpp:78-80) |
| `CircularBuffer` move-only (copy deleted) | ✅ Correct (circular_buffer.hpp:11-14) |
| `Skip()` method exists | ✅ Correct (circular_buffer.hpp:21, .cpp:134-142) |
| Corruption recovery in `TryRead` marks empty, advances read_index, updates counter | ✅ Correct (circular_buffer.cpp:87-94) |
| Zero-initialization of record headers in `Initialize` | ✅ Correct (shm.cpp:195-209) |
| Only `test_sync` links `Threads::Threads` | ✅ Correct (CMakeLists.txt:31) |
| `validate_config` returns `None` / raises `ValueError` | ✅ Correct (validate.py:20) |
| Lock uses `bool` return type as spec correction | ✅ Correct (sync.hpp:10, sync.cpp:13-25) |
| `TryRead` null-pointer safety for output args | ✅ Good (circular_buffer.cpp:98-103) |
| `Open()` sanity-check bounds on `total_size` | ✅ Good (shm.cpp:62-66) |
| All specified unit tests present | ✅ All 15 tests present |
| `operator<<` for `Error` enum (beyond spec, useful) | ✅ Added (common.hpp:23-34) |
| `CircularBuffer::Init` input validation | ✅ (circular_buffer.cpp:8-10) |
| Test adaptations for two-step Open and buffer sizes | ✅ Correctly adapted |
| `__atomic` builtins match spec memory orders | ✅ (sync.cpp:7-64) |
| `CMakeLists.txt` matches spec exactly | ✅ |

---

## Specification Ambiguity Notes

1. **`Write()` blocking semantics**: The spec says *"If it returns false, return `Error::Busy`"* — this implies bounded spinning. However, IPC writers often want blocking writes. If bounded spinning is truly desired, fix C1 as described. If blocking writes are intended, update the spec.

2. **`Read()` corruption forwarding**: The spec doesn't specify what `Read` should do when `TryRead` returns `Corrupted`. The consensus from the corruption-detection test (spec lines 595–619) is that after corruption, the buffer should self-heal and subsequent reads should work. The current implementation returns `Corrupted` immediately; it should spin past it (see M3).

---

## Test Coverage Gaps

No missing required tests. Potential additions for future iterations:

- `Skip()` is not unit-tested. A test that writes records, skips one via `Skip()`, then reads to verify expected counters would catch M2.
- `WaitUntilEmptyAndLock` is not directly tested.
- `ShmManager::Attach` rejection of bad magic/version is not tested.
- `max_records > 1_000_000` (JSON validation maximum) is not tested.

