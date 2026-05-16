# Iteration 2 Findings — 2026-05-16 Review

## Critical

### C1. Dual-config include collision is a real compile-time problem not fully solved (§2.3, §2.6)
**Section**: §2.3, §2.6
**Issue**: The plan acknowledges that including `lpipe_gen_all.hpp` from both hvac and ego directories would cause a filename collision since both generate `lpipe_gen_all.hpp`. The solution is to include `lpipe_gen_all.hpp` from one config and individual headers from the other. However, `lpipe_gen_layout.hpp` is also generated per config and also shares a filename (e.g., `generated/hvac/lpipe_gen_layout.hpp` vs `generated/ego/lpipe_gen_layout.hpp`). The IVI example in iteration-4 (line 178) includes `lpipe_gen_layout.hpp` from the ego directory after including `lpipe_gen_all.hpp` from hvac. Since `lpipe_gen_layout.hpp` includes the per-interface headers via `#include "lpipe_gen_*.hpp"`, and these are resolved relative to the include path, the include guard `#pragma once` would prevent the second `lpipe_gen_layout.hpp` from being included if both are in the same TU with the same include path order. This needs careful testing. The actual risk is that `#pragma once` combined with `-I build/generated/hvac -I build/generated/ego` may resolve `lpipe_gen_layout.hpp` to the first directory in the include path, missing the second config's layout.
**Recommendation**: Consider giving layout headers a config-specific name (e.g., `lpipe_gen_hvac_layout.hpp`) instead of generic `lpipe_gen_layout.hpp`, or document a clear pattern for multi-config includes.

### C2. Template `${namespace}` usage in existing templates (§2.3)
**Section**: §2.3 (template updates)
**Issue**: The plan proposes changing the `interface_hpp.tmpl` from `namespace lpipe_gen` to `namespace ${namespace}`. However, the current template file uses `namespace lpipe_gen` (line 9 of interface_hpp.tmpl). The plan shows the new template using `${namespace}`, but doesn't address the `static_assert` guard inside the template. The current template has `static_assert(sizeof(${struct_name}) == ${python_size}, ...)`. If the namespace changes from `lpipe_gen` to `lpipe_gen_hvac`, the static_assert error message should ideally reference the config-specific namespace for clarity. This is cosmetic but could confuse debugging.

## Major

### M1. `kShmName` type should be `constexpr char[]` not `constexpr const char*` (§2.2)
**Section**: §2.2 (kShmName constant), line 41
**Issue**: The plan (and architecture §9.2) show:
```cpp
constexpr const char* kShmName = "/lpipe_hvac";
```
However, `constexpr const char*` is a pointer to a string literal, which means the pointer itself is a compile-time constant but the string data lives in the read-only segment. A more idiomatic and efficient approach would be:
```cpp
constexpr char kShmName[] = "/lpipe_hvac";
```
or even better, a `std::string_view` in C++17. The `const char*` approach works but creates a pointless indirection. More importantly, the `Endpoint` constructor takes `const char* shm_name`, so `kShmName` needs to be implicitly convertible to `const char*`. All approaches satisfy this, but `constexpr char[]` avoids one pointer dereference at runtime.

### M2. CMake target `generate_lpipe` in existing CMakeLists.txt needs to be removed (§2.4)
**Section**: §2.4 (CMake changes)
**Issue**: The existing root `CMakeLists.txt` has a `generate_lpipe` target that references `config/example_interfaces.json`. The plan says to "replace the single `generate_lpipe` target with two targets" but doesn't explicitly call out removing the old target. The new CMake snippets show `generate_lpipe_hvac` and `generate_lpipe_ego` but don't remove the old `generate_lpipe`. This must be explicitly stated to avoid stale build targets.

### M3. `src/CMakeLists.txt` changes — removing include dir may break tests (§2.5)
**Section**: §2.5
**Issue**: The plan proposes removing `${CMAKE_BINARY_DIR}/generated` from `lpipe_core`'s include directories, and removing the `generate_lpipe` dependency. This is correct since the core library doesn't include generated headers. However, the existing `tests/test_generated.cpp` and `tests/test_integration.cpp` include `lpipe_gen_all.hpp` which resolves via this include path. Until the `tests/CMakeLists.txt` is updated in Iteration 5, removing this include path from the core library target could break the tests. This must be coordinated with the test CMake changes.

### M4. Generated file naming convention doesn't namespace the filenames (§2.6)
**Section**: §2.6 (Generated File Path Convention)
**Issue**: The plan shows file paths like:
- `generated/hvac/lpipe_gen_temperature.hpp`
- `generated/hvac/lpipe_gen_layout.hpp`
- `generated/ego/lpipe_gen_wheel_speeds.hpp`

The filenames are just `lpipe_gen_<interface_name>.hpp` without the config name prefix. This is fine for single-config usage, but when two configs have an interface with the same name (unlikely but possible), the filenames would collide within a single include directory search. Since each config has its own subdirectory, this is mitigated. However, it's worth noting that the `all_hpp.tmpl` includes use unqualified filenames like `#include "lpipe_gen_temperature.hpp"`, which resolve correctly only if the include path points to the right directory.
**Severity**: Major only if cross-config interface name collisions occur, which is unlikely but should be documented as a constraint.

### M5. The `layout_hpp.tmpl` template doesn't include a header guard config-specific suffix
**Section**: §2.3 (layout template)
**Issue**: The template shown includes `#pragma once` which is a common header guard. However, when two `lpipe_gen_layout.hpp` files exist in different directories, `#pragma once` should handle them correctly since they have different paths. But if a compiler doesn't support `#pragma once` (rare), the traditional `#ifndef` guard would need a config-specific macro name. The current template doesn't show a `#ifndef` guard, relying solely on `#pragma once`. This is fine for modern compilers but should be documented as a requirement.

## Minor

### m1. Python `string.Template` uses `$` for substitution, not `${}` by default (§2.2)
**Section**: §2.2
**Issue**: The plan mentions using Python `string.Template` for template substitutions. The syntax `${namespace}` works with `string.Template` for named placeholders. However, the current templates use `${struct_name}`, `${members}`, etc. which are also valid `string.Template` syntax. The plan is consistent here.

### m2. Template variable name `shm_name` vs `kShmName` (§2.2)
**Issue**: The plan uses `${shm_name}` as the template variable name for the shared memory name constant. The generated output should be `constexpr const char* kShmName = "/lpipe_hvac";` where `"/lpipe_hvac"` is the value of `shm_name`. This is clear and correct.

### m3. Generated output file names should be consistent — the plan shows `lpipe_gen_<iface>.hpp` for per-interface headers (§2.6)
**Issue**: This is consistent with the current naming convention. No issue.