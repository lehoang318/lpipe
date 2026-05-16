# Iteration 2 Implementation Findings

**Date:** 2026-05-16
**Reviewer:** Peer Developer
**Plan reference:** `/mnt/wspace/c-cpp/lpipe/iteration-2.md`

---

## Summary

The Iteration 2 implementation is **mostly correct** — the core generator, templates, and CMake changes match the plan well. However, there is **one latent build break** in the benchmarks target and several stale references that will cause confusion or failures in future iterations.

---

## Findings

### F1. [HIGH] `benchmarks/CMakeLists.txt` still references deleted `generate_lpipe` target

**File:** `benchmarks/CMakeLists.txt` (lines 5, 9)
**Plan says:** Remove old `generate_lpipe` target (§2.5)

**Issue:** Both `bench_latency` and `bench_throughput` declare `add_dependencies(... generate_lpipe)`. The `generate_lpipe` target no longer exists. If anyone builds with `-DLPIPE_BUILD_BENCHMARKS=ON`, CMake will fail with:

```
Cannot add target-level dependencies to non-existent target "generate_lpipe"
```

The plan (§2.5, §2.6) explicitly mentions updating `src/CMakeLists.txt`, `tests/CMakeLists.txt`, and `examples/CMakeLists.txt`, but **never mentions benchmarks**. This is an oversight.

**Fix:** Either:
- (a) Comment out the benchmark targets (like examples/tests), or
- (b) Update dependencies to `generate_lpipe_hvac` (benchmarks likely use hvac config), or
- (c) Remove the benchmark subdirectory entirely until a later iteration.

---

### F2. [LOW] `test_integration.cpp` is still enabled but doesn't need generated headers

**File:** `tests/CMakeLists.txt` (line 11)

**Observation:** `test_integration` is still active (`add_lpipe_test(test_integration)`). This is **correct** — `test_integration.cpp` does NOT include any generated headers; it defines its own `Itf0Data`, `Itf1Data`, `Itf2Data` structs inline. It only depends on `lpipe_core`, which still builds correctly. No action needed.

---

### F3. [MEDIUM] Example source files are stale (commented-out CMake, but source still references old patterns)

**Files:** `examples/endpoint_A_example.cpp`, `examples/endpoint_B_example.cpp`
**Plan says:** Examples will be updated in Iteration 4 (§2.6)

**Issue:** The example CMakeLists.txt is correctly commented out, but the `.cpp` source files still reference:
- `#include "lpipe_gen_all.hpp"` (should be `#include "lpipe_gen_hvac_all.hpp"`)
- `lpipe_gen::` namespace (should be `lpipe_gen_hvac::`)

This won't break the build since the targets are disabled, but the source files are now dead code that will need a full rewrite in Iteration 4. Consider adding a `// STALE — will be rewritten in Iteration 4` header comment to each file to prevent confusion.

---

### F4. [MEDIUM] `test_generated.cpp` is stale (commented-out CMake, but source still references old patterns)

**File:** `tests/test_generated.cpp`
**Plan says:** `test_generated` will be updated in Iteration 5

**Issue:** Same as F3 — the CMake is correctly commented out, but the source file still references:
- `#include "lpipe_gen_all.hpp"` (should include both `lpipe_gen_hvac_all.hpp` and `lpipe_gen_ego_all.hpp`)
- `lpipe_gen::` namespace (should be `lpipe_gen_hvac::` and `lpipe_gen_ego::`)
- Old interface names (`vehicle_state`, `diagnostics`) instead of hvac/ego interfaces
- Old expected sizes and offsets (computed for `example_interfaces.json`, not hvac/ego)

This is a significant rewrite, not just an include-path fix. The plan acknowledges this (§5.2 of iteration-5.md), but the current stale file may mislead someone who reads it before Iteration 5.

---

### F5. [LOW] Documentation references stale patterns

**Files:** `README.md`, `INTEGRATION.md`, `examples/README.md`

**Issues:**
- `README.md` (line 79): Shows `python3 scripts/lpipe_gen.py config/hvac.json generated/hvac/` — this is actually **correct** for manual invocation. But line 262 references `config/example_interfaces.json` as "Legacy v1 config (kept for backward ref)" — the file was deleted.
- `INTEGRATION.md` (lines 106, 142): Shows `#include "lpipe_gen_all.hpp"` — should be config-specific.
- `examples/README.md` (line 86): References `config/example_interfaces.json` — the file was deleted.

These are documentation-only issues but will confuse developers reading the docs.

---

### F6. [INFO] Generator implementation matches plan exactly

**File:** `scripts/lpipe_gen.py`

All changes match §2.3 of the plan:
- `namespace = f"lpipe_gen_{config.name}"` ✓
- `shm_name = f"/lpipe_{config.name}"` ✓
- `generate_interface_header()` accepts `namespace` parameter ✓
- `generate_layout_header()` accepts `namespace`, `shm_name`, `config_name` parameters ✓
- `generate_all_header()` accepts `namespace`, `config_name` parameters ✓
- Output filenames: `lpipe_gen_{config_name}_layout.hpp` and `lpipe_gen_{config_name}_all.hpp` ✓
- Per-interface filenames unchanged: `lpipe_gen_{iface.name}.hpp` ✓
- `struct_cache` optimization passed between functions ✓

---

### F7. [INFO] Templates match plan exactly

**Files:** `templates/interface_hpp.tmpl`, `templates/layout_hpp.tmpl`, `templates/all_hpp.tmpl`

- `interface_hpp.tmpl`: Uses `${namespace}` throughout, matches §2.4 spec ✓
- `layout_hpp.tmpl`: Uses `${namespace}`, includes `kShmName` constant, matches §2.4 spec ✓
- `all_hpp.tmpl`: No template changes needed; generator computes `include_list` dynamically with config-specific layout filename ✓

---

### F8. [INFO] CMake changes match plan

**Files:** `CMakeLists.txt`, `src/CMakeLists.txt`

- Old `generate_lpipe` target removed ✓
- `generate_lpipe_hvac` and `generate_lpipe_ego` targets added with correct DEPENDS ✓
- `src/CMakeLists.txt` has no generated dependency or include dir ✓
- Config files `config/hvac.json` and `config/ego.json` exist with correct `name` fields ✓

---

### F9. [INFO] `config/example_interfaces.json` correctly deleted

The plan says deletion is optional (§2.5), but since the old CMake target is removed and no other CMake target references it, deletion is the clean choice. Confirmed: file does not exist.

---

## Risk Assessment for Future Iterations

| Iteration | Risk | Notes |
|-----------|------|-------|
| **Iteration 3** | Low | Does not depend on generated headers; only core library changes |
| **Iteration 4** | Medium | Examples need full rewrite (new includes, namespaces, config-specific paths). Benchmark target must be fixed first (F1). |
| **Iteration 5** | Medium | `test_generated.cpp` needs full rewrite (F4). `test_integration.cpp` is fine as-is (F2). |

---

## Recommended Actions Before Merging

1. **[Required]** Fix `benchmarks/CMakeLists.txt` — either comment out or update dependencies (F1)
2. **[Recommended]** Add `// STALE` comments to `test_generated.cpp` and example `.cpp` files (F3, F4)
3. **[Recommended]** Update `README.md` line 262 to remove reference to deleted `example_interfaces.json` (F5)
4. **[Deferred to Iteration 4]** Rewrite example source files
5. **[Deferred to Iteration 5]** Rewrite `test_generated.cpp`
