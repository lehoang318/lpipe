# Implementation Plan — lpipe v2 (Service-Oriented Architecture)

## Overview

This document describes the high-level roadmap to refactor lpipe from a per-interface mixed-roles model to a service-oriented architecture where each JSON config has exactly one Owner and one or more Readers.

## Iteration Summary

| Iteration | Scope | Estimated Work |
|-----------|-------|----------------|
| **Iteration 1** | Config & Schema Changes | Medium |
| **Iteration 2** | Code Generator Changes | Medium |
| **Iteration 3** | Core Library (common.hpp, endpoint) | Large |
| **Iteration 4** | Examples & Integration | Medium |
| **Iteration 5** | Tests & Documentation | Large |

## Iteration 1: Config & Schema Changes

**Goal**: Update JSON config format and Python validation to support the `"name"` field. Create new example configs (`hvac.json`, `ego.json`). Update `schema.py` validation rules.

### Key Changes
- Add `"name"` field to JSON config schema (required, valid C identifier, 1–63 chars)
- Update `Config` dataclass in `schema.py` to include `name: str`
- Add validation rule for `name` field
- Create `config/hvac.json` (owned by bcm)
- Create `config/ego.json` (owned by esp)
- Update `test_validation.py` with tests for the `name` field
- **Keep** `config/example_interfaces.json` (still needed by the root CMakeLists.txt until Iteration 2 removes the old `generate_lpipe` target)

### Output Artifacts
- `config/hvac.json` (new)
- `config/ego.json` (new)
- `scripts/schema.py` (modified)
- `scripts/test_validation.py` (modified)

## Iteration 2: Code Generator Changes

**Goal**: Update `lpipe_gen.py` to emit `kShmName` constant. Update templates. Support config-specific namespaces (`lpipe_gen_<name>`). **Rename generated filenames to be config-specific** (`lpipe_gen_<name>_all.hpp`, `lpipe_gen_<name>_layout.hpp`) to prevent `#pragma once` collisions. Update CMake to generate from multiple configs and **explicitly remove** the old single `generate_lpipe` target.

### Key Changes
- `lpipe_gen.py` reads `name` from config, emits `kShmName` constant in layout header
- Layout template gains `kShmName` placeholder, uses config-specific filename: `lpipe_gen_${name}_layout.hpp`
- Umbrella include template uses config-specific filename: `lpipe_gen_${name}_all.hpp`
- Per-interface headers use config-specific namespace: `lpipe_gen_<name>`
- Per-interface filenames remain unchanged: `lpipe_gen_<iface>.hpp` (unique within a config)
- Top-level `CMakeLists.txt`: **explicitly remove the old `generate_lpipe` target** and replace with `generate_lpipe_hvac` and `generate_lpipe_ego` targets
- `src/CMakeLists.txt`: remove `generate_lpipe` dependency and `${CMAKE_BINARY_DIR}/generated` include dir (core library doesn't include generated headers)

### Output Artifacts
- `scripts/lpipe_gen.py` (modified)
- `templates/layout_hpp.tmpl` (modified)
- `templates/interface_hpp.tmpl` (modified)
- `templates/all_hpp.tmpl` (modified)
- `CMakeLists.txt` (modified — old target removed, new targets added)
- `src/CMakeLists.txt` (modified — deps and include dirs removed)

## Iteration 3: Core Library Changes

**Goal**: Refactor `common.hpp`, `endpoint.hpp`, `endpoint.cpp`, `error.hpp` for the service-oriented model. **Bump LPIPE_VERSION to 2**. Rename `creator_pid` to `owner_pid`. Simplify `InterfaceMeta` by removing `sender_pid` and `next_counter`. Change `Role` enum to `{Owner, Reader}`. **Remove `InterfaceConfig` struct entirely** and update `Endpoint` constructor to take `(const InterfaceDef* defs, ...)` directly. Implement config-level fcntl lock. Add `AccessDenied` error code.

### Key Changes
- `common.hpp`:
  - `LPIPE_VERSION` = 2 (bumped from 1 due to InterfaceMeta layout change)
  - `Role` enum: `{Sender, Receiver}` → `{Owner, Reader}`
  - `ShmHeader::creator_pid` → `ShmHeader::owner_pid`
  - `InterfaceMeta`: remove `sender_pid`, `next_counter`; enlarge `_padding` to 48
  - **Remove `InterfaceConfig` struct** entirely (was just `{InterfaceDef def;}`)
- `error.hpp`: Add `AccessDenied = -30`
- `endpoint.hpp` / `endpoint.cpp`:
  - Constructor: takes `(const InterfaceDef* defs, uint32_t count, Role role, const char* shm_name)` — single Role, no InterfaceConfig wrapper
  - `role()` returns single `Role`, no index parameter
  - `write()` on Reader → returns `Error::AccessDenied` (not `InvalidArg`)
  - `read()` available to both Owner and Reader (no role check)
  - Config-level fcntl lock on `ShmHeader` range `[0, 64)` instead of per-interface locks
  - Owner initializes `expected_counter = 0` and `last_seen_session_id = UINT64_MAX` for ALL interfaces (both Owner and Reader), so Owner can read if needed
- `shm.hpp` / `shm.cpp`: No changes (generic shm layer)

### Output Artifacts
- `include/lpipe/common.hpp` (modified — version bump, role rename, InterfaceMeta simplification, InterfaceConfig removal)
- `include/lpipe/error.hpp` (modified — add AccessDenied)
- `include/lpipe/endpoint.hpp` (modified — constructor signature, role(), write guard)
- `src/endpoint.cpp` (modified — remove per-iface role logic, config-level lock, owner_pid rename, Owner init of read state)
- `include/lpipe/circular_buffer.hpp` (modified — remove `meta_->next_counter = next_counter` line)

## Iteration 4: Examples & Integration

**Goal**: Create new example programs for the service-oriented model. Update `examples/README.md`. Remove old examples.

### Key Changes
- Create `examples/bcm_example.cpp` — Owner of hvac config (writes temperature, humidity, air_quality; **checks write() return values for BufferFull**)
- Create `examples/esp_example.cpp` — Owner of ego config (writes wheel_speeds, brake_states; **checks write() return values for BufferFull**)
- Create `examples/ivi_example.cpp` — Reader of both hvac and ego (uses config-specific filenames: includes both `lpipe_gen_hvac_all.hpp` and `lpipe_gen_ego_all.hpp`)
- Remove `examples/endpoint_A_example.cpp` and `examples/endpoint_B_example.cpp`
- Update `examples/CMakeLists.txt`
- Update `examples/README.md`
- Update `tools/lpipe_cleanup.cpp` if needed (pattern match updated)

### Output Artifacts
- `examples/bcm_example.cpp` (new)
- `examples/esp_example.cpp` (new)
- `examples/ivi_example.cpp` (new)
- `examples/CMakeLists.txt` (modified)
- `examples/README.md` (modified)
- `examples/endpoint_A_example.cpp` (deleted)
- `examples/endpoint_B_example.cpp` (deleted)
- `tools/lpipe_cleanup.cpp` (modified if needed)

## Iteration 5: Tests, Benchmarks & Documentation

**Goal**: Rewrite tests for the new model. Update documentation. Fix benchmarks.

### Key Changes
- `test_integration.cpp`: Rewrite for Owner/Reader model (single role per Endpoint, multi-config readers)
- `test_generated.cpp`: Update for new hvac/ego configs (test generated structs, sizes, offsets; use config-specific include filenames)
- `test_shm.cpp`: Minor updates if `creator_pid` → `owner_pid` affects tests
- `test_circular_buffer.cpp`: Update for `InterfaceMeta` field changes (`sender_pid`, `next_counter` removed; rename/remove sender_pid test)
- `benchmarks/bench_throughput.cpp`: Update for new Endpoint API (no InterfaceConfig wrapper)
- `benchmarks/bench_latency.cpp`: Update for `InterfaceMeta` field changes
- `tests/CMakeLists.txt`: Add include directories for multiple generated configs; keep `${CMAKE_BINARY_DIR}/generated` available for tests
- Documentation consistency check across all files

### Output Artifacts
- `tests/test_integration.cpp` (modified)
- `tests/test_generated.cpp` (modified)
- `tests/test_shm.cpp` (modified if needed)
- `tests/test_circular_buffer.cpp` (modified)
- `tests/CMakeLists.txt` (modified)
- `benchmarks/bench_throughput.cpp` (modified)
- `benchmarks/bench_latency.cpp` (modified)
- Documentation files (complete and consistent)

## Dependency Graph

```
Iteration 1 (Config/Schema)
    │
    ▼
Iteration 2 (Code Generator)
    │
    ▼
Iteration 3 (Core Library)
    │
    ▼
Iteration 4 (Examples)
    │
    ▼
Iteration 5 (Tests/Docs/Benchmarks)
```

Each iteration depends on the previous one. Iterations 4 and 5 have some overlap (docs can be written in parallel with tests).

**Note on cross-dependencies**: Iteration 2 must be completed before Iteration 3 can compile (generated headers needed). Iteration 5's integration tests require examples from Iteration 4 for smoke testing. If Iteration 3 introduces API changes not anticipated in Iteration 2 (e.g., `InterfaceConfig` removal), the generator and templates in Iteration 2 may need minor follow-up adjustments — the generated code only references `InterfaceDef`, not `InterfaceConfig`, so this specific change does not affect generation.

## Risk Areas

1. **`InterfaceMeta` layout change**: Removing `sender_pid` and `next_counter` changes the struct layout. All code that accesses these fields must be updated. The `session_id` field is still needed at the same offset (bytes 8-15). The `LPIPE_VERSION` bump to 2 ensures v1 and v2 segments cannot be silently misinterpreted.
2. **Namespace collision**: Two configs (hvac, ego) sharing the same generated constant names (`kInterfaceCount`, etc.) requires config-specific namespaces (`lpipe_gen_hvac`, `lpipe_gen_ego`). Config-specific filenames (`lpipe_gen_hvac_all.hpp`, `lpipe_gen_ego_all.hpp`) prevent `#pragma once` collisions when both are included in the same TU.
3. **Multi-config readers**: A process reading from multiple configs needs multiple `Endpoint` instances. Config-specific filenames make this straightforward.
4. **Config-level fcntl lock**: Switching from per-interface byte-range locks to a single ShmHeader-range lock simplifies the model but means only one Owner can exist per config (which is the desired behavior). fcntl on tmpfs may not work — document the limitation and `LPIPE_NO_FCNTL_LOCK` option.
5. **Backward compatibility**: This is a breaking change. All users must update their JSON configs to add `"name"` and update their C++ code to use the new `Role::Owner` / `Role::Reader` model with `InterfaceDef` directly.
6. **`InterfaceConfig` removal**: Since `InterfaceConfig` is removed entirely (it was just a thin wrapper around `InterfaceDef`), all code using `InterfaceConfig` must be updated to use `InterfaceDef` directly. This is a mechanical change but affects all user-facing API examples, tests, and benchmarks.
