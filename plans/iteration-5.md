# Iteration 5: Polish — Benchmarks, Examples, Documentation, Hardening

**Parent plan:** [implementation-plan.md](./implementation-plan.md)
**Depends on:** Iterations 1–4

---

## Objective

Validate performance, harden edge cases, write documentation, and prepare the project for real use.

---

## Output Artifacts

| File | Description |
|------|-------------|
| `benchmarks/bench_latency.cpp` | Latency benchmark: measure round-trip or one-way latency |
| `benchmarks/bench_throughput.cpp` | Throughput benchmark: records per second |
| `benchmarks/CMakeLists.txt` | Benchmark build configuration |
| `README.md` | Project overview, build instructions, usage guide |
| `architecture.md` | Final version (kept up to date with implementation) |
| Various hardening fixes | Error handling edge cases, signal safety, stale shm cleanup |

---

## Detailed Implementation Steps

### Step 5.1: Latency Benchmark (`benchmarks/bench_latency.cpp`)

1. Single-process benchmark using shared memory with an SPSC writer thread and reader thread.
2. Measure the time for one push + one pop (simulating one-way with two buffers for round-trip).
3. Run N iterations (e.g., 1,000,000), compute min/median/max/99th percentile latency.
4. Output results to stdout in a simple table format.
5. Also test with varying record sizes (small: 8 bytes, medium: 64 bytes, large: 4KB).

### Step 5.2: Throughput Benchmark (`benchmarks/bench_throughput.cpp`)

1. Two-process benchmark (fork) using the Endpoint API with per-interface roles.
2. Process A writes as fast as possible on its sender interfaces; Process B reads on its receiver interfaces.
3. Test bidirectional throughput: Process A sends on interfaces where it's sender, Process B sends on interfaces where it's sender — measure records/second in both directions simultaneously.
4. Measure records/second over a 5-second window.
5. Report throughput for different buffer sizes (64, 256, 1024, 4096 slots).

### Step 5.3: Benchmark CMake Integration

1. `benchmarks/CMakeLists.txt`:
   ```cmake
   add_executable(bench_latency bench_latency.cpp)
   target_link_libraries(bench_latency PRIVATE lpipe_core)
   add_dependencies(bench_latency generate_lpipe)

   add_executable(bench_throughput bench_throughput.cpp)
   target_link_libraries(bench_throughput PRIVATE lpipe_core)
   add_dependencies(bench_throughput generate_lpipe)
   ```
2. Top-level `CMakeLists.txt`: add option `LPIPE_BUILD_BENCHMARKS` (default `OFF`)

### Step 5.4: Hardening

1. **Signal safety**: Ensure `SIGINT`/`SIGTERM` during a `write()` or `read()` on any interface leaves the buffer in a recoverable state. Document that users should install signal handlers that set a flag rather than killing the process mid-operation. The removed `ready_flag` eliminates one class of mid-write corruption.

2. **Stale shared memory cleanup**: Document the `lpipe_cleanup` utility approach:
   - Provide a standalone `tools/lpipe_cleanup.cpp` that removes `/dev/shm/lpipe_*` segments.
   - Or document `rm /dev/shm/lpipe_*` as a manual fallback.
   - The `Mode::Recreate` option on `ShmRegion` can be used programmatically.

3. **Process crash during write**: Since `ready_flag` is removed, a sender crash between data write and `write_index` increment leaves the slot in a "written but unrevealed" state — the receiver will never see it (safe). A crash between `write_index` increment and the next operation leaves the receiver with a stale slot that can be recovered after sender restart (per-interface `session_id` change triggers counter reset for that interface only).

4. **Byte-range fcntl lock edge cases**: Document that on NFS or certain filesystems, `fcntl` byte-range locks on shm fds may not work. Provide a compile-time `LPIPE_NO_FCNTL_LOCK` option to disable the lock check (useful for single-process testing or environments without fcntl lock support).

5. **Alignment verification**: `static_assert` that `RecordHeader` and `InterfaceMeta` are properly aligned for atomic operations (already in Iteration 1 via `alignas(64)`).

6. **Size overflow check**: In Python generator, verify that `kTotalShmSize` fits in `uint64_t` and does not exceed 1 GiB.

7. **Name length validation**: Already done in `ShmRegion` constructor (Iteration 1) — validate `strlen(name) <= NAME_MAX`.

8. **`O_CLOEXEC` fallback**: Tested on target kernels; fallback to `fcntl(F_SETFD, FD_CLOEXEC)` for compatibility.

9. **Per-interface crash isolation hardening**: Add integration test that verifies:
   - Crash sender of itf0, restart: itf1 and itf2 data flow continues uninterrupted.
   - Crash sender of itf1, restart: itf0 and itf2 data flow continues uninterrupted.
   - Both senders crash simultaneously, both restart: all interfaces recover.

### Step 5.5: Write `README.md`

1. Project overview: what lpipe is, what problem it solves.
2. Features list (including per-interface roles, per-interface crash recovery, per-interface sender exclusivity via byte-range locks, layout validation).
3. Requirements: GCC 13+, CMake 3.25+, Python 3.10+, Linux.
4. Quick start:
   - Define interfaces in JSON
   - Generate headers: `python3 scripts/lpipe_gen.py config/my_interfaces.json generated/`
   - Build: `mkdir build && cd build && cmake .. && make`
   - Run examples.
5. API documentation: code snippets for `Endpoint` with `InterfaceConfig` arrays and per-interface roles. Example showing Process A as sender of itf0/itf2 and receiver of itf1; Process B as receiver of itf0/itf2 and sender of itf1.
6. JSON configuration reference: all fields, all types, limits.
7. Performance characteristics: expected latency/throughput numbers (filled after benchmarks).
8. Limitations: one sender and one receiver per interface. A process can be both sender and receiver on different interfaces. Two processes per shared memory region. No networking, no multi-writer/multi-reader per interface.
9. Crash recovery guide: how to restart a crashed sender for a given interface without data loss; per-interface session_id tracking.
10. License: MIT.

---

## Test Strategy

- Run benchmarks and verify numbers are in expected ranges:
  - One-way latency < 1 µs (for small records on modern x86)
  - Throughput > 10M records/sec
- Run integration test under `valgrind` one more time
- Manually test crash recovery per interface: kill -9 the sender of itf0, verify itf1 continues normally, restart itf0 sender, verify data continuity on itf0
- Manually test stale shm: run Endpoint that creates shm, kill -9, run again with Recreate, verify it overwrites stale shm
- Run `ls /dev/shm/ | grep lpipe` after test suite to verify no leaks

---

## Acceptance Criteria

- [ ] Benchmarks run and produce plausible numbers (documented in README)
- [ ] All hardening items addressed (signal-safety documented, timeouts, overflow checks, fcntl fallback)
- [ ] `README.md` is complete and accurate
- [ ] `architecture.md` matches the final implementation
- [ ] Full build (`cmake --build build`) succeeds with zero warnings
- [ ] Full test suite passes (`ctest --output-on-failure`)
- [ ] No stale shared memory leaks after test suite completes (verify `ls /dev/shm/ | grep lpipe` is empty)
- [ ] Benchmark executables run without errors (with `LPIPE_BUILD_BENCHMARKS=ON`)
