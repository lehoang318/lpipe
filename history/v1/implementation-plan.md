# LPIPE Implementation Plan

## Master Plan Overview

This document provides the high-level roadmap for implementing the lpipe library. Each iteration is described in full detail in its own file (`iteration-N.md`). Implementations must be executed sequentially — each iteration's acceptance criteria must be satisfied before proceeding to the next.

| Iteration | Name / Focus | Brief Summary | Key Deliverables |
|-----------|-------------|---------------|-----------------|
| **1** | Core Primitives | Shared memory RAII wrapper, lock-free SPSC circular buffer, error codes, layout structures (with per-interface session_id and sender_pid in InterfaceMeta, creator_pid in ShmHeader), synchronization protocol | `ShmRegion`, `TypedCircularBuffer<T>`, `RecordHeader`, `InterfaceMeta`, `Role` enum, `InterfaceConfig`, unit tests for shm and buffer |
| **2** | JSON Validation | Python tooling to parse and validate JSON interface configurations with clear error messages | `schema.py`, `test_validation.py`, `example_interfaces.json` |
| **3** | Code Generation | Python generator reads validated JSON and emits C++ headers with struct definitions, `static_assert` size guards, and layout offset constants | `lpipe_gen.py`, template files, generated headers, compilation test |
| **4** | Endpoint API & Integration | Single `Endpoint` class with per-interface role declarations; shm creation by sender of first interface; crash recovery (per-interface session_id), layout validation, bounds checking, per-interface byte-range fcntl sender exclusivity; fork-based integration test with per-interface roles | `Endpoint`, integration test, example programs |
| **5** | Polish | Performance benchmarks (latency & throughput), edge-case hardening (signal safety, stale shm cleanup, fcntl fallback), complete README, final architecture doc sync | Benchmarks, README, hardening fixes, final documentation |

---

## Execution Order

Iterations must be completed **one by one, in numerical order**:

```
Iteration 1 ──► Iteration 2 ──► Iteration 3 ──► Iteration 4 ──► Iteration 5
     ▲               │               │               │               │
     │               │               │               │               │
     └───────────────┴───────────────┴───────────────┴───────────────┘
                    (Iteration 2 is independent of 1)
```

- **Iteration 1**: No dependencies. Foundation for all subsequent C++ work.
- **Iteration 2**: No dependencies. Can run in parallel with Iteration 1, but must complete before Iteration 3.
- **Iteration 3**: Depends on Iteration 2 (schema validation). Compilation tests depend on Iteration 1 headers.
- **Iteration 4**: Depends on Iteration 1 (core primitives) and Iteration 3 (generated headers).
- **Iteration 5**: Depends on all previous iterations.

---

## Detailed Plans

Full implementation details for each iteration are in the corresponding file:

- [Iteration 1](./iteration-1.md) — Core Primitives: shared memory, circular buffer, synchronization
- [Iteration 2](./iteration-2.md) — JSON Schema & Validation
- [Iteration 3](./iteration-3.md) — Code Generation
- [Iteration 4](./iteration-4.md) — Endpoint API & Integration
- [Iteration 5](./iteration-5.md) — Polish: benchmarks, examples, documentation

---

## Key Design Decisions

These changes are reflected in all iteration plans:

| Decision | Rationale |
|----------|-----------|
| `ready_flag` removed from `RecordHeader` | Redundant with monotonic index protocol; eliminates `Error::NotReady` |
| Counter state moved from `TypedCircularBuffer` to `Endpoint` | Enables on-demand buffer creation without counter reset |
| `ShmRegion` stores shm name for `shm_unlink` | Enables RAII cleanup of shared memory |
| `ShmRegion::Mode::CreateOrOpen` for shm creator | Crash recovery: detects existing segment, resumes without zeroing |
| `session_id` in `InterfaceMeta` (per-interface) | Each interface's receiver can independently detect its sender restart for counter reset. `std::atomic<uint64_t>` for safe cross-process acquire-load. |
| `sender_pid` in `InterfaceMeta` (per-interface) | Tracks which process is the sender for each specific interface. `std::atomic<uint32_t>` for safe cross-process read. |
| `creator_pid` in `ShmHeader` | Tracks which process created the shared memory (sender of first interface). Historical — not for liveness checks. |
| `ShmHeader.initialized` flag | Prevents startup race: creator sets to 1 after all descriptors written; opener spin-waits before validating layout. |
| Single `Endpoint` class with per-interface `Role` | Replaces separate Sender/Receiver; enables processes to be both sender and receiver on different interfaces |
| Per-interface `InterfaceConfig` array | Each process declares its role (Sender/Receiver) per interface |
| SHM creation by sender of first interface | The process that is Sender for interface[0] creates the shm; the other process opens it |
| Per-interface byte-range `fcntl(F_SETLK)` locks | Multiple senders in different processes for different interfaces can coexist; crash isolation per interface |
| `next_counter` in `InterfaceMeta` | Persists counter on every push (best-effort). Written BEFORE release fence so visibility guaranteed if index advanced. Counter sequence is session-local; resets to 1 on sender restart (new session). |
| `O_CLOEXEC` on shm fd | Prevents fd leaks to child processes |
| Placement-new (not `memset`) for atomic objects | Avoids undefined behavior on shared memory atomics |
| `static_assert(is_always_lock_free)` | Compile-time enforcement of lock-free atomics |
| `static_assert(sizeof(...) == python_size)` | Catches Python/C++ layout divergence |

---

## Quality Gates

Before moving to the next iteration, the following must be true:

- [ ] All tests for the current iteration pass (`ctest` returns 0)
- [ ] Build succeeds with zero warnings at `-Wall -Wextra -Wpedantic`
- [ ] No undefined behavior (Valgrind/TSan clean for C++ tests)
- [ ] Acceptance criteria checklist in `iteration-N.md` is fully checked
- [ ] No stale shared memory leaks (`ls /dev/shm/ | grep lpipe` is empty after tests)
- [ ] All new code follows the project style and conventions established in earlier iterations

---

## Summary of All Files

| File | Iteration | Action |
|------|-----------|--------|
| `CMakeLists.txt` | 1 | Create |
| `src/CMakeLists.txt` | 1 | Create (updated in I3, I4) |
| `include/lpipe/error.hpp` | 1 | Create |
| `include/lpipe/common.hpp` | 1 | Create (Role enum, InterfaceConfig added) |
| `include/lpipe/shm.hpp` | 1 | Create |
| `include/lpipe/circular_buffer.hpp` | 1 | Create |
| `include/lpipe/endpoint.hpp` | 4 | Create |
| `src/shm.cpp` | 1 | Create |
| `src/endpoint.cpp` | 4 | Create |
| `tests/CMakeLists.txt` | 1 | Create (updated in I3, I4) |
| `tests/test_shm.cpp` | 1 | Create |
| `tests/test_circular_buffer.cpp` | 1 | Create |
| `tests/test_generated.cpp` | 3 | Create |
| `tests/test_integration.cpp` | 4 | Create |
| `scripts/schema.py` | 2 | Create |
| `scripts/lpipe_gen.py` | 3 | Create |
| `scripts/test_validation.py` | 2 | Create |
| `templates/interface_hpp.tmpl` | 3 | Create |
| `templates/layout_hpp.tmpl` | 3 | Create |
| `templates/all_hpp.tmpl` | 3 | Create |
| `config/example_interfaces.json` | 2 | Create |
| `examples/CMakeLists.txt` | 4 | Create |
| `examples/endpoint_A_example.cpp` | 4 | Create |
| `examples/endpoint_B_example.cpp` | 4 | Create |
| `benchmarks/CMakeLists.txt` | 5 | Create |
| `benchmarks/bench_latency.cpp` | 5 | Create |
| `benchmarks/bench_throughput.cpp` | 5 | Create |
| `README.md` | 5 | Create |
| `architecture.md` | (pre) | Updated: all Critical/Major findings addressed; per-interface Endpoint model |

**Removed files** (from old Sender/Receiver model):
| `include/lpipe/sender.hpp` | — | Replaced by `endpoint.hpp` |
| `include/lpipe/receiver.hpp` | — | Replaced by `endpoint.hpp` |
| `src/sender.cpp` | — | Replaced by `endpoint.cpp` |
| `src/receiver.cpp` | — | Replaced by `endpoint.cpp` |
| `examples/sender_example.cpp` | — | Replaced by `endpoint_A_example.cpp` / `endpoint_B_example.cpp` |
| `examples/receiver_example.cpp` | — | Replaced by `endpoint_A_example.cpp` / `endpoint_B_example.cpp` |
