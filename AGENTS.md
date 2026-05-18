# lpipe

Zero-dependency C++17 IPC library over POSIX shared memory with lock-free SPSC ring buffers and JSON-driven codegen. Linux-only (POSIX shm).

## Build

```bash
mkdir -p build && cd build && cmake .. && make -j$(nproc)
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake .. -DLPIPE_BUILD_BENCHMARKS=ON   # needs Google Benchmark
```

- `src/CMakeLists.txt` is deleted — library (`lpipe_core`) is defined in the top-level `CMakeLists.txt`
- New options: `-DLPIPE_BUILD_EXAMPLES=OFF` (default ON), `-DLPIPE_BUILD_TESTS=OFF` (default ON)
- `lpipe_generate_headers()` helper function available for downstream consumers to run codegen
- Codegen targets renamed: `generate_lpipe_hvac` → `lpipe_gen_hvac`, `generate_lpipe_ego` → `lpipe_gen_ego`
- Codegen (`scripts/lpipe_gen.py`) runs automatically via CMake custom targets
- Generated headers land at `build/generated/{hvac,ego}/` (gitignored)
- `librt` linked conditionally on older glibc (`check_library_exists(rt shm_open)`)
- fcntl advisory locks on `/dev/shm` (tmpfs) may be silently ignored on some kernels → compile with `-DLPIPE_NO_FCNTL_LOCK` if duplicate Providers can start

## Tests

```bash
cd build && make -j$(nproc) && ctest --output-on-failure
./build/tests/test_shm                        # 9 shm region tests
./build/tests/test_circular_buffer             # 18 ring buffer tests
./build/tests/test_generated                   # 28 generated code tests (needs hvac+ego)
./build/tests/test_integration                 # 30 fork-based e2e tests (needs hvac)
python3 -m unittest scripts/test_validation.py -v   # 70+ Python schema validation tests
```

- Custom test framework: `TEST(name)` / `ENDTEST()` macros with `main()` returning `g_failures > 0`
- Integration tests use `fork()` for multi-process scenarios (Provider in child, Consumer in parent)
- `test_generated` depends on **both** `lpipe_gen_hvac` + `lpipe_gen_ego` (see `tests/CMakeLists.txt`)
- `test_integration` depends on `lpipe_gen_hvac`
- `make` before running tests — generated headers are required at compile time

## Architecture

- **Public API** (recommended): generated `lpipe_gen_<name>::Provider` / `Consumer` wrappers with compile-time typed methods (`write_temperature()`, `read_temperature_ptr()`, etc.). Default-constructed — no explicit `ServiceConfig` needed.
- **Internal API** (`lpipe::internal`): `Provider`, `Consumer`, `Endpoint`, `ShmRegion`, `TypedCircularBuffer`
- **Internal headers**: All live in `src/` (not `include/lpipe/internal/`). Use the single re-export `#include "lpipe/internal.hpp"` to pull in all internal symbols.
- **Namespace split**: `lpipe::internal` for all impl detail; `lpipe::` for public `Error`, `AttributeDef`, `ServiceConfig`
- **SPSC per attribute**: only one process may call `read()` on a given attribute. Two readers on the same attribute race on `read_index` → corruption. "Multiple Consumers" means different processes reading different attributes of the same service.
- **Losing ring buffer**: Provider always writes (never `BufferFull`). Consumer auto-catches-up when `write_index - read_index > max_records`. `CounterMismatch` only for genuine corruption, not catch-up.
- **Crash recovery**: per-attribute `session_id` incremented on Provider restart; Consumers detect change and reset counter tracking. Old-session unread data may be overwritten in losing mode.
- **Provider exclusivity**: `fcntl(F_SETLK, F_WRLCK)` on ShmHeader range `[0, 64)`. Auto-released on crash.
- **Zero external dependencies**: C++17 + POSIX only. No Boost, no Google Test.

## Codegen details

- Input: `examples/config/{hvac,ego}.json` (or any valid config per `scripts/schema.py`)
- Output per config: `lpipe_gen_<attr>.hpp` + `lpipe_gen_<name>_layout.hpp` + `_all.hpp` + `_typed.hpp`
- Add new configs by adding a `add_custom_target` + `add_dependencies` in `CMakeLists.txt` (see existing `lpipe_gen_hvac` / `lpipe_gen_ego`)
- The `lpipe_generate_headers()` CMake function (defined in top-level `CMakeLists.txt`) handles guard clauses, output dir creation, and dependency tracking automatically
- JSON schema constraints: version must be `"1"`, name is a C identifier (1-63 chars), max 64 attributes, max 65536 records per attribute, bytes fields require `"size"` (1-65536), total SHM ≤ 1 GiB

## API usage notes

- Prefer the reference API `read(attr, data)` (zero heap alloc) over `read_ptr()` (heap alloc per call) in hot paths
- Use `read_ptr(index, &err)` overload for discriminated error handling (vs `nullptr` which loses error info)
- The `non-owning` constructors (`Provider(lpipe::internal::Provider&)`) are for testing — the internal object must outlive the wrapper
- Generated `Provider` and `Consumer` wrappers are default-constructed — no explicit `ServiceConfig` needed
- `BufferFull` (-1) is retained in the `Error` enum for API compat but **never returned**

## Stale shm cleanup

```bash
rm /dev/shm/lpipe_*
# or
./build/tools/lpipe_cleanup
```

## OpenCode agent workflow

`.opencode/agents/` defines an orchestrator-driven workflow: orchestrator delegates to architect → peer_architect → developer → peer_developer → tester in strict phases. Orchestrator cannot edit or run bash directly. Each subagent has specific permissions (see frontmatter).
