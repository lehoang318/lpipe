# Iteration 5: Tests, Benchmarks & Documentation

## Goal
Rewrite all tests for the service-oriented model. Update benchmarks. Finalize all documentation. This is the validation iteration — everything must pass and be consistent.

## Scope

### 5.1 Rewrite `tests/test_integration.cpp`

Complete rewrite for the Owner/Reader model. The old tests assumed per-interface mixed roles — all must be replaced. Uses `const lpipe::InterfaceDef defs[]` (InterfaceConfig removed).

**New test structure:**

| Test | Description | Verification |
|------|-------------|-------------|
| **Owner writes, Reader reads** | Fork: parent=Owner writes N records on 2 interfaces. Child=Reader reads N from both. | Data matches, counters correct |
| **Reader cannot write** | Reader Endpoint calls `write()` → returns `Error::AccessDenied` | Check error code |
| **Owner can read own data** | Owner writes then immediately reads back on same interface (single process, no concurrent Reader) | Data matches |
| **Duplicate Owner prevented** | Parent=Owner creates shm. Child tries to create another Owner on same config → throws `ShmLockFailed` | Exception caught via fork/pipe sync |
| **Duplicate Owner — LPIPE_NO_FCNTL_LOCK** | When compile flag is defined, second Owner does NOT throw (test is skipped or passes without exception) | Compile-time behavior |
| **Crash recovery — Owner restart** | Owner writes 10 records, exits. New Owner writes 5 records. Reader drains old then new. | Counter resets to 1 for new session |
| **Multi-config Reader** | Two Owners (hvac, ego). One Reader reads from both Endpoints. | All data received from both configs |
| **Layout mismatch** | Owner with 2 interfaces. Reader with 3 interfaces → throws `LayoutMismatch` | Exception caught |
| **Version mismatch** | v2 Reader opening v1 segment → version check fails with clear error | Exception caught, "version mismatch" |
| **Bounds checking** | `write(999)` and `read(999)` throw `std::out_of_range` | Exception caught |
| **Accessors** | `role()`, `count()`, `header()` return correct values | Field validation |
| **InterfaceMeta session_id** | Owner restart increments session_id. Reader detects change. | Session isolation per interface |

**Test data types**: Use generated types from hvac config where possible. Tests use `const lpipe::InterfaceDef defs[]` arrays (no InterfaceConfig).

**Helper changes:**
- `read_with_retry()` — unchanged conceptually, but uses new Endpoint API
- `write_with_retry()` — unchanged
- Remove `ShmCleanup` (use `ShmRegion::Mode::Recreate` for cleanup instead, or keep as-is)
- `unique_name()` generation updated for new naming convention

### 5.2 Update `tests/test_generated.cpp`

Rewrite to test both hvac and ego generated headers. **Uses config-specific umbrella includes** for both configs.

**Include handling:**
```cpp
#include "lpipe_gen_hvac_all.hpp"  // config-specific filename
#include "lpipe_gen_ego_all.hpp"   // config-specific filename — no collision
```

Both include directories are specified via CMake (`-I build/generated/hvac -I build/generated/ego`). Since filenames are unique, `#pragma once` handles both independently.

**New test structure:**

| Test | Description | Verification |
|------|-------------|-------------|
| **hvac type traits** | `temperature`, `humidity`, `air_quality` are standard layout and trivially copyable | `is_standard_layout_v`, `is_trivially_copyable_v` |
| **ego type traits** | `wheel_speeds`, `brake_states` are standard layout and trivially copyable | Same |
| **hvac struct sizes** | `sizeof(temperature) == 4` (float32), `sizeof(humidity) == 4` (float32), `sizeof(air_quality) == 4` (uint32) | Size checks |
| **ego struct sizes** | `sizeof(wheel_speeds) == 16` (4x float32), `sizeof(brake_states) == 4` (4x uint8) | Size checks |
| **hvac InterfaceDef constants** | `kInterfaceDef_temperature.name == "temperature"`, max_records=64, record_size=20 (16+4 aligned to 4) | Field checks |
| **ego InterfaceDef constants** | `kInterfaceDef_wheel_speeds.name == "wheel_speeds"`, record_size=32 (16+16 aligned to 4) | Field checks |
| **brake_states record_size** | `sizeof(RecordHeader) + sizeof(brake_states) = 16 + 4 = 20`, aligned to 1 = 20 | Exact match |
| **kShmName constants** | hvac → `"/lpipe_hvac"`, ego → `"/lpipe_ego"` | String comparison |
| **hvac kTotalShmSize** | Computed: ShmHeader(64) + 3xInterfaceDesc(384) + 3x(buffer + meta) = expected | Exact match |
| **ego kTotalShmSize** | Computed similarly | Exact match |
| **Offset consistency** | Buffer offset < meta offset < kTotalShmSize. Buffers and metas don't overlap | Bounds checks |
| **Struct instance creation** | Create each struct, set fields, read back | Values match |
| **Namespace isolation** | `lpipe_gen_hvac::temperature` and `lpipe_gen_ego::wheel_speeds` are distinct types | Compile-time (type system) |

### 5.3 Update `tests/test_shm.cpp`

**Minor changes:**
- No structural changes needed to `ShmRegion` tests (shm layer is unchanged)
- If any test references `creator_pid` → update to `owner_pid`
- Verify config-level fcntl lock works (test that locking `[0, 64)` prevents another process from locking the same range)
- The existing byte-range lock tests (`test_byte_range_lock`, `test_lock_release_on_close`) are still valid and should pass
- Test count: ~9–10 tests (no structural changes)

### 5.4 Update `tests/test_circular_buffer.cpp`

**Changes needed:**
- **Test for `sender_pid` removal**: The current test `test_session_sender` (or similarly named test that accesses `InterfaceMeta.sender_pid`) must be updated:
  - Remove all assertions about `sender_pid` field (it no longer exists in `InterfaceMeta`)
  - Keep all assertions about `session_id` field (it still exists at the same offset)
  - Rename test from `test_session_sender` to `test_session_id_atomic` or similar
- **Test for `ShmHeader` fields**: Update `creator_pid` → `owner_pid`.
- **`next_counter` persistence test**: No existing test specifically checks the `InterfaceMeta.next_counter` field directly. The `try_push()` method passes `next_counter` by reference and the local variable is used, not the shared-memory field. No test changes needed for `next_counter` removal beyond verifying the `InterfaceMeta` struct layout.
- All existing ring buffer functional tests (push/pop, full/empty, wrap-around, counter mismatch, timestamps, dual buffers) should pass unchanged.
- Test count: ~10–11 tests (one test removed/renamed for sender_pid)

### 5.5 Update Benchmarks

**`benchmarks/bench_latency.cpp`:**
- Uses `TypedCircularBuffer<T>` directly — no `Endpoint` dependency
- Update if any `InterfaceMeta` fields referenced (e.g., `sender_pid` or `next_counter`)
- Remove any references to removed fields
- Likely minimal changes needed

**`benchmarks/bench_throughput.cpp`:**
- Uses `Endpoint` API with per-interface `InterfaceConfig` including `Role`
- Update to new Endpoint constructor: takes `(const InterfaceDef* defs, ...)`, single `Role` parameter
- `InterfaceConfig` removed — use `InterfaceDef` directly
- Update `unique_name()` helper
- Update include paths for config-specific generated headers

**Note**: Benchmarks are not built by default (`LPIPE_BUILD_BENCHMARKS` defaults to OFF). They only need to compile, not necessarily produce meaningful results for CI.

### 5.6 Update `tests/CMakeLists.txt`

```cmake
function(add_lpipe_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE lpipe_core)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

add_lpipe_test(test_shm)
# test_shm only needs core library, no generated headers

add_lpipe_test(test_circular_buffer)
# test_circular_buffer only needs core library, no generated headers

# test_generated needs BOTH hvac and ego generated headers
add_executable(test_generated test_generated.cpp)
target_link_libraries(test_generated PRIVATE lpipe_core)
target_include_directories(test_generated PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego
)
add_dependencies(test_generated generate_lpipe_hvac generate_lpipe_ego)
add_test(NAME test_generated COMMAND test_generated)

# test_integration needs at least hvac generated headers
add_executable(test_integration test_integration.cpp)
target_link_libraries(test_integration PRIVATE lpipe_core)
target_include_directories(test_integration PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
)
add_dependencies(test_integration generate_lpipe_hvac)
add_test(NAME test_integration COMMAND test_integration)
```

**Note on include directories**: `${CMAKE_BINARY_DIR}/generated` is removed from `lpipe_core`'s include dirs (done in Iteration 2). Tests get their own per-target include directories pointing to the specific generated config directories they need.

### 5.7 Finalize Documentation

All documentation files should be complete and consistent by this point:

| Document | Status |
|----------|--------|
| `architecture.md` | Written in planning phase |
| `README.md` | Written in planning phase |
| `implementation-plan.md` | Written in planning phase |
| `iteration-1.md` through `iteration-5.md` | Written in planning phase |
| `examples/README.md` | Modified in Iteration 4 |
| `LICENSE` | Unchanged (MIT) |

**Documentation consistency checklist:**
- `architecture.md` matches implementation (Role enum, Endpoint API, InterfaceMeta layout, LPIPE_VERSION=2)
- `README.md` quick start works with new examples
- Example code in all docs compiles against v2 API (uses `InterfaceDef` directly, not `InterfaceConfig`)
- Error codes documented match `error.hpp` (`AccessDenied`, not `InvalidArg`, for Reader writing)
- JSON schema documentation matches `schema.py` validation
- `_padding[48]` used consistently in both code and diagrams (not `_reserved[48]`)
- Config-specific filenames used consistently in all include examples
- All references to `INTEGRATION.md` removed (file does not exist in current codebase)

### 5.8 Update `tools/lpipe_cleanup.cpp`

Minor update: the cleanup tool searches for `lpipe_*` prefixed files in `/dev/shm`. Since all shm names now start with `/lpipe_`, the existing prefix match `"lpipe_"` is correct. No changes needed unless we want to add config-name filtering.

## Test Strategy

### Automated Tests (CTest):
```
$ ctest
test_shm              — 9 tests
test_circular_buffer  — 10 tests (sender_pid test removed/renamed)
test_generated        — ~12 tests (hvac + ego)
test_integration      — ~12 tests (Owner/Reader model)
```

### Manual Verification:
1. Run all tests: `ctest --output-on-failure`
2. All tests must pass with 0 failures
3. Build with `-Wall -Wextra -Wpedantic` — no warnings
4. Build with `Release` mode — no warnings, optimized
5. Build with `-DLPIPE_NO_FCNTL_LOCK` — verify duplicate Owner test is skipped/adapted, no compile errors
6. Build with `-DLPIPE_BUILD_BENCHMARKS=ON` — verify benchmarks compile

### Integration Smoke Test:
```bash
# Clean up any stale shm
rm -f /dev/shm/lpipe_*

# Run bcm, esp, and ivi
./bcm_example &
BCM_PID=$!
./esp_example &
ESP_PID=$!
sleep 2

# Run ivi for 5 seconds, capture output
timeout 5 ./ivi_example > /tmp/ivi_output.txt

# Verify output format
head -5 /tmp/ivi_output.txt

# Cleanup
kill $BCM_PID $ESP_PID 2>/dev/null
```

Expected output contains lines matching:
```
[<node>] <mmm dd, yyyy hh:mm:ss>: {<property name>: <value>; ...}
```
where `<node>` is `bcm` or `esp`.

## Output Artifacts
| Artifact | Action |
|----------|--------|
| `tests/test_integration.cpp` | REWRITE (Owner/Reader model, multi-config, InterfaceDef) |
| `tests/test_generated.cpp` | REWRITE (hvac + ego configs, config-specific includes) |
| `tests/test_shm.cpp` | MODIFY (owner_pid rename, config-level lock test) |
| `tests/test_circular_buffer.cpp` | MODIFY (InterfaceMeta field removals, rename sender_pid test) |
| `tests/CMakeLists.txt` | MODIFY (multi-config include dirs for tests) |
| `benchmarks/bench_throughput.cpp` | MODIFY (Endpoint API, InterfaceDef, no InterfaceConfig) |
| `benchmarks/bench_latency.cpp` | MODIFY (if InterfaceMeta fields referenced) |
| `tools/lpipe_cleanup.cpp` | VERIFY (no changes likely needed) |
| Documentation files | VERIFY (consistency check, remove INTEGRATION.md refs) |

## Dependencies
- Iteration 4 (examples for smoke testing)
- Iteration 3 (core library API)
- Iteration 2 (generated headers with config-specific filenames)
- Iteration 1 (config files)

## Risk Assessment
- **High risk**: Test changes are extensive. Integration tests with fork() are timing-sensitive and may need tuning.
- **Mitigation**: Keep test data types simple. Use generous timeouts. Test with `ctest --repeat-until-fail 10` to catch flaky tests.
- `test_circular_buffer.cpp` changes are minimal — only the `InterfaceMeta` field references need updating. The core ring buffer behavior is unchanged. The sender_pid test must be removed/renamed.
- `test_shm.cpp` changes are minimal — the ShmRegion layer is unchanged.
- Benchmarks must be verified manually (not run in CI by default since `LPIPE_BUILD_BENCHMARKS` defaults to OFF).
- Config-specific filenames eliminate the `#pragma once` collision risk when including headers from multiple configs in tests.
