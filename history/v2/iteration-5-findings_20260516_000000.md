# Iteration 5 Findings — 2026-05-16 Review

## Critical

### C1. Multi-config CMake include directory ordering for test_generated (§5.2, §5.6)
**Section**: §5.6 (CMakeLists.txt for tests), §5.2 (test_generated.cpp includes)
**Issue**: The `test_generated` target includes both `-I build/generated/hvac` and `-I build/generated/ego`. When the test file includes `#include "lpipe_gen_all.hpp"` from the hvac directory and then `#include "lpipe_gen_layout.hpp"` from the ego directory, the compiler will search include directories in order. If `generated/hvac/lpipe_gen_layout.hpp` is found first (because hvac comes first in the include path), the ego layout constants will never be included. The `#pragma once` guard means the second layout header won't be parsed.
This is the same fundamental issue as in Iteration 4 (C1). The test plan acknowledges this (lines 57-64) but the proposed include sequence:
```cpp
#include "lpipe_gen_all.hpp"  // from hvac dir (primary)
#include "lpipe_gen_wheel_speeds.hpp"
#include "lpipe_gen_brake_states.hpp"
#include "lpipe_gen_layout.hpp"  // from ego dir
```
will NOT work because `#pragma once` in `lpipe_gen_layout.hpp` (included by `lpipe_gen_all.hpp` from hvac) will prevent the second `lpipe_gen_layout.hpp` from ego from being included.

**Recommendation**: This is a blocking issue. The layout header must be given a config-specific name (e.g., `lpipe_gen_hvac_layout.hpp` and `lpipe_gen_ego_layout.hpp`), or the `all_hpp.tmpl` must include the layout header with a relative path, or a different inclusion strategy must be used.

## Major

### M1. Test for "Duplicate Owner prevented" requires single-process testing mode (§5.1, line 19)
**Section**: §5.1, test table
**Issue**: The test "Duplicate Owner prevented" requires creating two `Endpoint` instances with `Role::Owner` for the same config. In v2, this requires two processes (or one process with `LPIPE_NO_FCNTL_LOCK` disabled) because the first Owner holds a fcntl lock. But `LPIPE_NO_FCNTL_LOCK` is a compile-time flag. The test plan (line 301) says "Config-level fcntl lock" test, and line 19 says "Two Owner Endpoints for same config → second throws `ShmLockFailed`". However, if `LPIPE_NO_FCNTL_LOCK` is defined, this test would fail because there's no lock. The current test (test_integration.cpp, `test_sender_exclusivity`) uses fork() and a pipe for synchronization. The v2 test must do something similar. The plan mentions fork() in the test strategy but doesn't provide detailed fork synchronization code.

### M2. `test_circular_buffer.cpp` — test for `sender_pid` removal (§5.4, line 78)
**Section**: §5.4
**Issue**: The current `test_circular_buffer.cpp` has a test called "session_id and sender_pid" (test 10, line 483-517). This test directly accesses `InterfaceMeta.sender_pid`. In v2, `sender_pid` is removed from `InterfaceMeta`. The test must be rewritten:
- Remove the `sender_pid` assertions (lines 494-497, 503-507).
- Keep the `session_id` assertions (lines 490-492, 499-502, 509-516).
- The test should be renamed to something like "session_id atomic operations".

### M3. `test_circular_buffer.cpp` — test for `next_counter` persistence (§5.4, line 79)
**Section**: §5.4
**Issue**: The plan says "Test for `next_counter` persistence: Either remove (if the test specifically tests the shared-memory `next_counter` field) or adapt." Looking at the current `test_circular_buffer.cpp`, there is no explicit test for `InterfaceMeta.next_counter` persistence. The `next_counter` field is only used indirectly through `try_push()` which modifies `next_counter` via a reference parameter. In v2, the `next_counter` is removed from `InterfaceMeta`, meaning line 58 of `circular_buffer.hpp` (`meta_->next_counter = next_counter;`) will be removed. The existing circular buffer tests all pass local `next_counter` and `expected_counter` variables. They don't test `meta_->next_counter` directly. So no test changes are needed for `next_counter` persistence — only the `InterfaceMeta` struct layout changes and the removal of `meta_->next_counter = next_counter;` line in `circular_buffer.hpp`.

### M4. Integration test for Owner-can-read needs careful design (§5.1, line 20)
**Section**: §5.1, "Owner can also read" test
**Issue**: The plan says "Owner writes then immediately reads back, verify data matches". This is the single-consumer case where the Owner is the only reader. The test should verify:
1. Owner writes N records to interface 0
2. Owner reads N records from interface 0
3. Data matches, counters match
But this should NOT be tested with a concurrent Reader, because both reading the same `read_index` would cause data corruption. The test should be in a single process (no fork) with a single Owner Endpoint that both writes and reads.

### M5. `ShmHeader.version` should be updated (§5.1)
**Section**: §5.1 (implied by iteration-3 finding M4)
**Issue**: Since `InterfaceMeta` layout changes and `ShmHeader` fields change (`creator_pid` → `owner_pid`), the `LPIPE_VERSION` constant should be bumped from 1 to 2. The test for version mismatch should be updated, and the `endpoint.cpp` validation code should check `hdr->version == LPIPE_VERSION` (which it already does). If the version is not bumped, a v1 Reader could open a v2 segment and misinterpret the layout.

### M6. `test_shm.cpp` doesn't test `owner_pid` specifically (§5.3)
**Section**: §5.3
**Issue**: The plan says "If any test references `creator_pid` → update to `owner_pid`". The current `test_shm.cpp` doesn't reference `creator_pid` directly (it tests `ShmRegion` API, not `ShmHeader` fields). The `test_circular_buffer.cpp` does reference `creator_pid` in test 11 (line 522-561, which tests `ShmHeader` fields including `creator_pid`). So the update from `creator_pid` to `owner_pid` affects `test_circular_buffer.cpp`, not `test_shm.cpp`.

## Minor

### m1. Test count estimates are rough (§5.7, lines 162-166)
**Issue**: The plan estimates "9 tests" for `test_shm`, "11 tests" for `test_circular_buffer`, "~12 tests" for `test_generated`, and "~10 tests" for `test_integration`. These are reasonable estimates but the actual count will differ:
- `test_shm`: 9 tests currently, no structural changes expected → 9-10 tests
- `test_circular_buffer`: 11 tests currently, minus sender_pid test refactoring → 10-11 tests
- `test_generated`: needs to cover both hvac and ego configs, kShmName constants → 10-15 tests
- `test_integration`: complete rewrite → 8-12 tests

### m2. Benchmark update assumptions (§5.5)
**Section**: §5.5
**Issue**: The plan mentions updating `bench_latency.cpp` and `bench_throughput.cpp` but these files are listed in the project structure. The `LPIPE_BUILD_BENCHMARKS` option defaults to OFF, so benchmarks aren't built by default. The plan should note that benchmark updates are low priority and only need to compile, not necessarily produce meaningful results for CI.

### m3. `tools/lpipe_cleanup.cpp` — no changes needed (§5.8)
**Section**: §5.8
**Issue**: The plan says "No changes needed unless we want to add config-name filtering." This is correct — the cleanup tool searches for `lpipe_*` files in `/dev/shm`, which still works for v2 configs since all names start with `/lpipe_`.

### m4. Documentation consistency checklist (§5.7)
**Section**: §5.7, lines 146-151
**Issue**: The checklist mentions `INTEGRATION.md` which doesn't exist in the current codebase and isn't created in any iteration's output artifacts. Either it should be removed from the checklist, or the plan should include creating it.

### m5. The `test_integration.cpp` rewrite must handle `InterfaceConfig` change (§5.1)
**Section**: §5.1
**Issue**: The current `test_integration.cpp` uses `InterfaceConfig` with `Role` per interface: `{kItf0Def, lpipe::Role::Sender}`. The v2 `InterfaceConfig` no longer has a `Role` field — it's just `{kItf0Def}`. The test rewrite must use the new `Endpoint` constructor that takes a single `Role` parameter, not per-interface roles. All tests must be restructured around the Owner/Reader dichotomy instead of the mixed Sender/Receiver model. The plan acknowledges this but doesn't emphasize that every single test in the file needs to be rewritten from scratch.