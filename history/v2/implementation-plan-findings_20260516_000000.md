# Implementation Plan Findings — 2026-05-16 Review

## Critical

### C1. Iteration dependency graph is strict but iterations 4 and 5 have hidden cross-dependencies (lines 131-149)
**Section**: Dependency Graph (lines 131-147)
**Issue**: The plan states "Each iteration depends on the previous one" and the dependency graph shows a linear chain. However, Iteration 5 (Tests) depends on generated headers from Iteration 2 and the core library from Iteration 3, but it also depends on working examples from Iteration 4 for integration smoke testing. Meanwhile, Iteration 4 (Examples) depends on iterators 2 and 3. This means Iteration 5 cannot fully validate its tests until Iterations 2, 3, and 4 are all complete. The plan acknowledges this at line 149 but doesn't call out a specific risk: if Iteration 3 introduces API changes that weren't anticipated in Iteration 2, the generated headers may need regeneration, creating a circular dependency between iterations 2 and 3.

## Major

### M1. Iteration 3 says "no changes" to `shm.hpp` / `shm.cpp` but the Owner lock changes affect ShmRegion (line 72)
**Section**: Iteration 3, line 72
**Issue**: The plan says `shm.hpp` / `shm.cpp` have "No changes (generic shm layer)". However, the architecture changes the lock strategy from per-interface byte-range locks to a config-level fcntl lock on `[0, sizeof(ShmHeader))`. The `ShmRegion::acquire_byte_range_lock()` method already exists and is generic enough to handle this — the Endpoint just calls it with different parameters. So indeed no changes are needed to `shm.hpp` / `shm.cpp` itself. However, the existing `shm.hpp` documentation comment (line 43) says "Used for per-interface sender exclusivity" which will become outdated and should be updated. This is a minor documentation issue in `shm.hpp`, but the plan says "No changes" which is slightly inaccurate.

### M2. Iteration 5 doesn't address `LPIPE_NO_FCNTL_LOCK` test scenario (line 286)
**Section**: Iteration 3, line 231; Iteration 5
**Issue**: The implementation plan introduces `LPIPE_NO_FCNTL_LOCK` as a compile-time guard (iteration-3, line 231-236) but Iteration 5 (Tests) doesn't mention testing with this flag enabled. Tests like "Duplicate Owner prevented" (iteration-5, line 19) would behave differently with `LPIPE_NO_FCNTL_LOCK` — the test would need to be skipped or adapted. The test strategy should explicitly mention this.

### M3. Missing `INTEGRATION.md` artifact tracking (Iteration 4, line 92)
**Section**: Iteration 4, line 83-93
**Issue**: Iteration 4 lists `Update INTEGRATION.md (already done above)` as a task, but `INTEGRATION.md` doesn't exist in the current codebase and isn't mentioned in the architecture doc or README. It's unclear what content this file should contain or whether it's actually "already done." The output artifacts table doesn't list `INTEGRATION.md`.

### M4. `config/example_interfaces.json` deletion timing (Iteration 1, line 27)
**Section**: Iteration 1, line 27, 130
**Issue**: Iteration 1 says to delete `config/example_interfaces.json` (replaced by hvac/ego), but this file is currently used by the CMakeLists.txt `generate_lpipe` custom target (line 18 of root CMakeLists.txt). Until the new `generate_lpipe_hvac` and `generate_lpipe_ego` targets are created in Iteration 2, deleting this file will break the build. Iteration 1 and 2 must either be done atomically, or the deletion must be deferred to Iteration 2 when the new targets are ready.

### M5. Iteration 3 risk assessment understates `InterfaceMeta` layout change impact (line 326-327)
**Section**: Iteration 3, line 326
**Issue**: The risk assessment says "The `InterfaceMeta` struct still has `session_id` at the same offset (bytes 8-15). Only the fields after byte 16 change." This is correct — `write_index` (offset 0, 4 bytes), `read_index` (offset 4, 4 bytes), `session_id` (offset 8, 8 bytes) are unchanged. But this overlooks the fact that the current code's `InterfaceMeta` has `sender_pid` at offset 16 and `next_counter` at offset 20, and the v2 code removes both. Any existing shared memory data written by v1 will have `sender_pid` and `next_counter` populated at those offsets. If a v2 Reader opens a v1 shared memory segment, it would misinterpret those bytes as `_padding`. The plan doesn't address version compatibility at all (which is acknowledged in §5 risk area), but the iteration-3 risk assessment should mention that v1 shared memory segments are not forward-compatible.

### M6. `test_generated.cpp` size expectations need updating (Iteration 5, lines 47-48)
**Section**: Iteration 5, lines 44-48
**Issue**: The plan states `sizeof(temperature) == 4`, `sizeof(humidity) == 4`, `sizeof(air_quality) == 4`, and `sizeof(wheel_speeds) == 16`, `sizeof(brake_states) == 4`. However, these depend on struct packing. The `temperature` struct has a single `float32` -> 4 bytes, correct. But `brake_states` has 4× `uint8` fields. Due to struct packing rules, `sizeof(brake_states)` might be 4 (no padding needed since all fields are `uint8`), but this depends on the compiler's `alignof` for the struct. The plan says `kInterfaceDef_wheel_speeds.record_size=32 (16+16 aligned to 4)`. Let's verify: `sizeof(RecordHeader) = 16`, `sizeof(wheel_speeds) = 16` (4× float32), `alignof(wheel_speeds) = 4`. So `record_size = align_up(16 + 16, 4) = 32`. This is correct. But the assertion about `sizeof` must match what the Python generator computes, which uses `compute_struct_layout`. The plan says "4× uint8" for brake_states, but this means `sizeof(brake_states) = 4` and `alignof = 1`, giving `record_size = align_up(16 + 4, 1) = 20`. This contradicts line 48 which doesn't specify brake_states record_size but implies alignment matters.

## Minor

### m1. Iteration numbering starts at 1 but the dependency graph uses 0-based? (lines 8-14)
**Section**: Iteration Summary (lines 8-14)
**Issue**: Minor — the table shows Iterations 1-5, consistent with the filenames. No actual error. Removing this note.

### m2. Iteration 2 output artifacts list doesn't include CMake changes for `src/CMakeLists.txt` explicitly
**Section**: Iteration 2, Output Artifacts table
**Issue**: The table lists `CMakeLists.txt (modified)` for the root-level and `src/CMakeLists.txt (modified)` isn't in the table but is described in section 2.5. The table at the bottom should include it for completeness.

### m3. Iteration 5 says "9 tests" for test_shm but current code has 9 tests (lines 162-167)
**Section**: Iteration 5, test count estimates
**Issue**: Line 163 says "test_shm — 9 tests" which matches the current `test_shm.cpp`. Line 164 says "test_circular_buffer — 11 tests" but the current `test_circular_buffer.cpp` has 11 tests. These counts are correct for v1 but will likely change in v2. The "11 tests" for test_circular_buffer might be off after InterfaceMeta changes remove sender_pid assertions.

### m4. `InterfaceMeta` layout verification assertion (Iteration 3, line 309)
**Section**: Iteration 3, line 306-309
**Issue**: The plan says "Verify `sizeof(InterfaceMeta) == 64`, fields at correct offsets" as a test, but doesn't specify what the correct offsets are for each field in v2. The offsets should be explicitly documented: `write_index` at offset 0, `read_index` at offset 4, `session_id` at offset 8, `_padding` starting at offset 16.

### m5. Risk area #5 about backward compatibility (line 157)
**Section**: Risk Areas, line 157
**Issue**: The plan acknowledges "This is a breaking change" but doesn't discuss migration strategy or version bumping. The `ShmHeader.version` field is currently fixed at `1`. If v2 segments have a different `InterfaceMeta` layout, readers should check the version field. But there's no plan to change the version number, meaning v2 code would see `version=1` and assume v1 layout. This should be addressed.