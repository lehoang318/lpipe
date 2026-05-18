# lpipe CMake Build System Architecture

> **Scope**: This document describes the CMake build system architecture ONLY.
> For application-level architecture (IPC design, shared memory layout, etc.), see the original `architecture.md` which has been preserved at `architecture-app.md`.

## 1. Build Tree Layout (Post-Refactor)

```
lpipe/
├── CMakeLists.txt                    # Top-level: library target, options, helper function
├── src/
│   ├── CMakeLists.txt                # [DELETED — library defined at top-level]
│   ├── shm.cpp
│   ├── endpoint.cpp
│   ├── shm.hpp                       # internal header (private to lpipe_core)
│   ├── endpoint.hpp                  # internal header
│   ├── provider.hpp                  # internal header
│   ├── consumer.hpp                  # internal header
│   ├── circular_buffer.hpp           # internal header
│   └── internal_types.hpp            # internal header
├── include/lpipe/
│   ├── common.hpp                    # public header
│   ├── error.hpp                     # public header
│   └── internal.hpp                  # public re-export hub for internal symbols
├── examples/
│   ├── CMakeLists.txt                # calls lpipe_generate_headers(), defines example targets
│   ├── config/
│   │   ├── hvac.json
│   │   └── ego.json
│   ├── bcm_example.cpp
│   ├── esp_example.cpp
│   └── ivi_example.cpp
├── tests/
│   ├── CMakeLists.txt                # self-contained: calls lpipe_generate_headers()
│   ├── test_shm.cpp
│   ├── test_circular_buffer.cpp
│   ├── test_generated.cpp
│   └── test_integration.cpp
├── benchmarks/
│   ├── CMakeLists.txt                # unchanged
│   ├── bench_latency.cpp
│   └── bench_throughput.cpp
├── scripts/
│   ├── lpipe_gen.py
│   ├── schema.py
│   └── test_validation.py
└── templates/
    ├── attribute_hpp.tmpl
    ├── layout_hpp.tmpl
    ├── all_hpp.tmpl
    └── typed_hpp.tmpl
```

## 2. Dependency Graph

```
                          Top-Level CMakeLists.txt
                          ┌──────────────────────┐
                          │ lpipe_core (STATIC)   │
                          │  src/shm.cpp          │
                          │  src/endpoint.cpp      │
                          │  PUBLIC:  include/     │
                          │  INTERFACE: src/       │
                          └──────┬───────────────┘
                                 │ PRIVATE link
          ┌──────────────────────┼──────────────────────┐
          │                      │                      │
     (if EXAMPLES)          (if TESTS)            (if BENCHMARKS)
  ┌───────┴────────┐   ┌───────┴────────┐   ┌───────┴────────┐
  │ examples/       │   │ tests/          │   │ benchmarks/     │
  │                 │   │                 │   │                 │
  │ gen_hvac ──┐    │   │ gen_hvac ──┐    │   │ bench_latency   │
  │ gen_ego ───┤    │   │ gen_ego ───┤    │   │ bench_throughput│
  │            │    │   │            │    │   └─────────────────┘
  │ bcm ───────┤    │   │ test_shm   │    │
  │ esp ───────┤    │   │ test_cb    │    │
  │ ivi ───────┘    │   │ test_gen ──┤    │
  └─────────────────┘   │ test_int ──┘    │
                         └─────────────────┘

  Legend:
    ──►  link dependency (target_link_libraries PRIVATE)
    ──┐  depends on codegen (add_dependencies)
```

Key design rules:
- `examples/` and `tests/` are **independent** sub-trees — they both call `lpipe_generate_headers()`.
  Tests do **not** depend on example targets. They work whether examples are built or not.
- The `lpipe_generate_headers()` function has an internal `if(NOT TARGET ...)` guard so calling it
  from both `examples/` and `tests/` with the same `target_name` is safe (second call is a no-op).
- `lpipe_core` is defined in the top-level `CMakeLists.txt`, not in `src/CMakeLists.txt` (which is deleted).

## 3. The `lpipe_generate_headers()` Function

### 3.1 Contract

```cmake
lpipe_generate_headers(target_name config_json output_dir)
```

| Parameter    | Description                                                          |
|-------------|----------------------------------------------------------------------|
| `target_name` | Unique CMake custom target name (e.g. `lpipe_gen_hvac`)             |
| `config_json` | Path to JSON config file (e.g. `${CMAKE_SOURCE_DIR}/examples/config/hvac.json`) |
| `output_dir`  | Directory to write generated headers (e.g. `${CMAKE_BINARY_DIR}/generated/hvac`) |

### 3.2 Behavior

1. **Guard against duplicate definitions**: `if(NOT TARGET ${target_name})` so multiple subdirectories can safely call the function with the same `target_name`.
2. **Create output directory**: `cmake -E make_directory ${output_dir}`
3. **Run the code generator**: `python3 ${LPIPE_CODEGEN_SCRIPT} ${config_json} ${output_dir}`
4. **Declare dependencies** on:
   - The input JSON config file
   - `scripts/lpipe_gen.py`
   - `scripts/schema.py`
   - All template files in `templates/`

The dependencies ensure that changing any input triggers re-generation.

### 3.3 Implementation Sketch

```cmake
# Defined in top-level CMakeLists.txt before add_subdirectory calls

# Absolute path to the codegen script — stored so it works from any scope
set(LPIPE_CODEGEN_SCRIPT "${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py")

function(lpipe_generate_headers target_name config_json output_dir)
    if(NOT TARGET ${target_name})
        # Use OUTPUT-based custom command for incremental builds
        set(sentinel "${output_dir}/.lpipe_gen_sentinel")
        add_custom_command(
            OUTPUT ${sentinel}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${output_dir}
            COMMAND python3 ${LPIPE_CODEGEN_SCRIPT} ${config_json} ${output_dir}
            COMMAND ${CMAKE_COMMAND} -E touch ${sentinel}
            COMMENT "Generating lpipe headers: ${target_name}"
            DEPENDS
                ${config_json}
                ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
                ${CMAKE_SOURCE_DIR}/scripts/schema.py
                ${CMAKE_SOURCE_DIR}/templates/attribute_hpp.tmpl
                ${CMAKE_SOURCE_DIR}/templates/layout_hpp.tmpl
                ${CMAKE_SOURCE_DIR}/templates/all_hpp.tmpl
                ${CMAKE_SOURCE_DIR}/templates/typed_hpp.tmpl
        )
        add_custom_target(${target_name} DEPENDS ${sentinel})
    endif()
endfunction()
```

> **Note on `LPIPE_CODEGEN_SCRIPT`**: We store the absolute path to the codegen script in a variable at the top-level scope (before `add_subdirectory`). This avoids `CMAKE_SOURCE_DIR` resolution issues inside functions. The function itself references this cached variable.

### 3.4 Idempotency Guarantee

Because the function guards with `if(NOT TARGET ${target_name})`:
- If `examples/CMakeLists.txt` calls `lpipe_generate_headers(lpipe_gen_hvac ...)`, the target is created.
- If `tests/CMakeLists.txt` then calls `lpipe_generate_headers(lpipe_gen_hvac ...)`, the function sees the target already exists and skips.
- The build system has exactly one `lpipe_gen_hvac` target, and both examples and tests can `add_dependencies(my_target lpipe_gen_hvac)`.

## 4. Top-Level CMakeLists.txt Design

### 4.1 Library Target

```cmake
add_library(lpipe_core STATIC
    src/shm.cpp
    src/endpoint.cpp
)

target_include_directories(lpipe_core
    PUBLIC    ${CMAKE_SOURCE_DIR}/include
    INTERFACE ${CMAKE_SOURCE_DIR}/src
)
```

**Why `PRIVATE` for `src/`?**
- Internal headers (`src/shm.hpp`, `src/circular_buffer.hpp`, etc.) should NOT be directly includable by consumers.
- The single re-export header `include/lpipe/internal.hpp` is the sanctioned public entry point.
- Consumers include `#include "lpipe/internal.hpp"` which transitively includes all internal headers.

**⚠️ Implication**: The `internal.hpp` re-export header currently uses relative includes:
```cpp
#include "internal_types.hpp"   // resolved via src/ on include path
#include "shm.hpp"               // resolved via src/ on include path
```
With `PRIVATE`, these are only resolvable during `lpipe_core`'s own compilation. For consumers that
include `internal.hpp`, they would need `src/` to be in their include path or `internal.hpp` would
need to use different include paths. 

**Resolution**: If we keep `src/` as PRIVATE, the `internal.hpp` public header must be updated to not depend on `src/` being in the include path. Options:
- (A) Use `${CMAKE_SOURCE_DIR}`-relative includes in `internal.hpp` (non-portable, ties to source layout).
- (B) Keep `src/` as `INTERFACE` (current behavior) — consumers can resolve internal headers but shouldn't.
- (C) Move internal headers into `include/lpipe/internal/` and use subdirectory-qualified includes.

**Recommended**: Option (B) for minimal disruption — keep `INTERFACE`. If strict encapsulation is desired later, pursue option (C) in a follow-up.

### 4.2 Project Options

```cmake
option(LPIPE_BUILD_EXAMPLES   "Build example applications" ON)
option(LPIPE_BUILD_TESTS      "Build test suite"           ON)
option(LPIPE_BUILD_BENCHMARKS "Build benchmarks"           OFF)
```

### 4.3 Conditional Subdirectories

```cmake
if(LPIPE_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(LPIPE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(LPIPE_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
```

Note: `enable_testing()` is moved inside the `LPIPE_BUILD_TESTS` guard (it was unconditional before).

## 5. examples/CMakeLists.txt Design

### 5.1 Responsibilities

1. **Generate headers** via `lpipe_generate_headers()` for hvac and ego configs.
2. **Define executable targets** for `bcm_example`, `esp_example`, `ivi_example`.
3. **Link** each example to `lpipe_core`.
4. **Set include directories** to access generated headers.
5. **Declare dependencies** on the generated custom targets.

### 5.2 Implementation Sketch

```cmake
# --- Code generation (moved here from top-level) ---
lpipe_generate_headers(lpipe_gen_hvac
    ${CMAKE_SOURCE_DIR}/examples/config/hvac.json
    ${CMAKE_BINARY_DIR}/generated/hvac
)
lpipe_generate_headers(lpipe_gen_ego
    ${CMAKE_SOURCE_DIR}/examples/config/ego.json
    ${CMAKE_BINARY_DIR}/generated/ego
)

# --- BCM example (Provider of hvac) ---
add_executable(bcm_example bcm_example.cpp)
target_link_libraries(bcm_example PRIVATE lpipe_core)
target_include_directories(bcm_example PRIVATE ${CMAKE_BINARY_DIR}/generated/hvac)
add_dependencies(bcm_example lpipe_gen_hvac)

# --- ESP example (Provider of ego) ---
add_executable(esp_example esp_example.cpp)
target_link_libraries(esp_example PRIVATE lpipe_core)
target_include_directories(esp_example PRIVATE ${CMAKE_BINARY_DIR}/generated/ego)
add_dependencies(esp_example lpipe_gen_ego)

# --- IVI example (Consumer of both) ---
add_executable(ivi_example ivi_example.cpp)
target_link_libraries(ivi_example PRIVATE lpipe_core)
target_include_directories(ivi_example PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego
)
add_dependencies(ivi_example lpipe_gen_hvac lpipe_gen_ego)
```

> **Key change**: The `lpipe_generate_headers()` calls now live in `examples/CMakeLists.txt` instead of the top-level. The examples subdirectory is self-contained for its code generation needs.

## 6. tests/CMakeLists.txt Design

### 6.1 Requirements

- **Self-contained**: Tests must work whether or not `LPIPE_BUILD_EXAMPLES=ON`.
- **No dependency on example targets**: Tests call `lpipe_generate_headers()` directly.
- **Idempotent**: If examples are also built, there's no conflict because `lpipe_generate_headers()` guards with `if(NOT TARGET ...)`.

### 6.2 Implementation Sketch

```cmake
function(add_lpipe_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE lpipe_core)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

# --- Code generation (self-contained, guarded by lpipe_generate_headers) ---
lpipe_generate_headers(lpipe_gen_hvac
    ${CMAKE_SOURCE_DIR}/examples/config/hvac.json
    ${CMAKE_BINARY_DIR}/generated/hvac
)
lpipe_generate_headers(lpipe_gen_ego
    ${CMAKE_SOURCE_DIR}/examples/config/ego.json
    ${CMAKE_BINARY_DIR}/generated/ego
)

# --- Tests that don't need generated headers ---
add_lpipe_test(test_shm)
add_lpipe_test(test_circular_buffer)

# --- test_generated needs BOTH hvac and ego ---
add_executable(test_generated test_generated.cpp)
target_link_libraries(test_generated PRIVATE lpipe_core)
target_include_directories(test_generated PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego
)
add_dependencies(test_generated lpipe_gen_hvac lpipe_gen_ego)
add_test(NAME test_generated COMMAND test_generated)

# --- test_integration needs hvac only ---
add_executable(test_integration test_integration.cpp)
target_link_libraries(test_integration PRIVATE lpipe_core)
target_include_directories(test_integration PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
)
add_dependencies(test_integration lpipe_gen_hvac)
add_test(NAME test_integration COMMAND test_integration)
```

### 6.3 Self-Contained Guarantee

When `-DLPIPE_BUILD_TESTS=ON -DLPIPE_BUILD_EXAMPLES=OFF`:
1. Top-level skips `add_subdirectory(examples)`.
2. Top-level calls `add_subdirectory(tests)`.
3. `tests/CMakeLists.txt` calls `lpipe_generate_headers()` — targets are created.
4. Test executables compile and link successfully.

When `-DLPIPE_BUILD_TESTS=ON -DLPIPE_BUILD_EXAMPLES=ON`:
1. `examples/CMakeLists.txt` calls `lpipe_generate_headers()` — targets are created.
2. `tests/CMakeLists.txt` calls `lpipe_generate_headers()` — `if(NOT TARGET)` guard triggers, targets already exist, no-ops.
3. Both examples and tests compile and link against the same generated targets.

## 7. Benchmarks (Unchanged)

The `benchmarks/CMakeLists.txt` remains as-is. No code generation is needed for benchmarks.

## 8. Backward Compatibility

### 8.1 External Integrators (Consumers of lpipe as a Subdirectory)

External projects that `add_subdirectory(third_party/lpipe)` will see:
- `lpipe_core` target available for linking (unchanged).
- `lpipe_generate_headers()` function available for their own configs (NEW).
- `LPIPE_BUILD_EXAMPLES`, `LPIPE_BUILD_TESTS`, `LPIPE_BUILD_BENCHMARKS` options available for toggling.
- Same include paths and library interface.

**Migration note**: External projects that previously called `add_custom_target` manually to generate headers can switch to `lpipe_generate_headers()`. The old pattern still works but is not idiomatic.

### 8.2 Integration.md Update

The `INTEGRATION.md` file's §2 "CMake Integration" section should be updated to use `lpipe_generate_headers()` instead of raw `add_custom_target`. This is noted in the iteration plans.

## 9. CMake Minimum Version and Constraints

- Minimum CMake version: **3.25** (unchanged)
- C++ Standard: **C++17** (unchanged)
- `add_custom_command` with `OUTPUT` sentinel + `add_custom_target DEPENDS` ensures codegen runs on-demand and skips when outputs are up-to-date
- `target_include_directories` with `INTERFACE` for `src/` (see §4.1) ensures internal headers are resolvable by consumers through `lpipe/internal.hpp`
