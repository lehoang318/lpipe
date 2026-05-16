# Iteration 4 Implementation Findings

**Date:** 2026-05-16
**Reviewer:** Peer Developer
**Scope:** `examples/bcm_example.cpp`, `examples/esp_example.cpp`, `examples/ivi_example.cpp`, `examples/CMakeLists.txt`, `examples/README.md`, deletion of old endpoint examples.

---

## Summary

Iteration 4 implementation is **correct and complete** for all scoped artifacts. The three new examples, CMakeLists.txt, and README.md all match the plan. The output format matches the user requirement `[<node>] <mmm dd, yyyy hh:mm:ss>: {<property name>: <value>; ...}`. Old examples are deleted.

However, there are **pre-existing issues from Iteration 3** in non-example files that will block the test suite and benchmarks from compiling. These are outside Iteration 4's scope but must be resolved before future iterations can run CI.

---

## Findings

### F1 — [PASS] bcm_example.cpp matches plan ✓
- Includes `"lpipe_gen_hvac_all.hpp"` ✓
- Uses `const lpipe::InterfaceDef defs[]` (no InterfaceConfig) ✓
- Creates `Endpoint(defs, 3, Role::Owner, kShmName)` ✓
- Temperature: sinusoidal 18–28°C (`23.0 + 5.0 * sin(tick * 0.1)`) ✓
- Humidity: cosine 30–70% (`50.0 + 20.0 * cos(tick * 0.1)`) ✓
- Air quality: 0–500 AQI (`100 + tick % 400`) ✓
- Checks `write()` return for `BufferFull`, logs to stderr ✓
- Signal handler (SIGINT/SIGTERM) ✓
- Sleeps 100ms per tick ✓

### F2 — [PASS] esp_example.cpp matches plan ✓
- Includes `"lpipe_gen_ego_all.hpp"` ✓
- Uses `const lpipe::InterfaceDef defs[]` ✓
- Creates `Endpoint(defs, 2, Role::Owner, kShmName)` ✓
- Wheel speeds: 4× float32 with per-wheel variations around base ✓
- Brake states: 4× uint8 alternating pattern ✓
- Checks `write()` return for `BufferFull` ✓
- Signal handler ✓
- Sleeps 50ms per tick ✓

### F3 — [PASS] ivi_example.cpp matches plan ✓
- Includes both `"lpipe_gen_hvac_all.hpp"` AND `"lpipe_gen_ego_all.hpp"` ✓
- Creates two Reader endpoints (hvac_ep + ego_ep) ✓
- `print_timestamp()` uses `localtime_r` + `strftime("%b %d, %Y %H:%M:%S")` ✓
- Polls all 5 interfaces, prints `[bcm]`/`[esp]` prefixed lines ✓
- Sleeps 10ms when all `BufferEmpty` ✓
- Signal handler ✓

### F4 — [PASS] CMakeLists.txt matches plan ✓
- Old endpoint_A/B targets removed ✓
- Three new targets: `bcm_example`, `esp_example`, `ivi_example` ✓
- Correct `target_include_directories` for each ✓
- Correct `add_dependencies` for each ✓
- IVI example includes both `generated/hvac` and `generated/ego` ✓

### F5 — [PASS] README.md is comprehensive ✓
- Documents all three examples with roles table ✓
- Includes mermaid sequence diagram ✓
- Build and run instructions ✓
- Expected output format documented ✓
- Old endpoint_A/B documentation removed ✓

### F6 — [PASS] Old examples deleted ✓
- `examples/endpoint_A_example.cpp` — deleted ✓
- `examples/endpoint_B_example.cpp` — deleted ✓
- No references to old examples in CMakeLists.txt ✓

### F7 — [PASS] Output format matches user requirement ✓
User requirement: `[<node>] <mmm dd, yyyy hh:mm:ss>: {<property name>: <value>; ...}`

Implementation output:
```
[bcm] May 16, 2026 14:30:01: {temperature: 22.5}
[esp] May 16, 2026 14:30:01: {wheel_speeds: fl=16.8; fr=16.7; rl=16.7; rr=16.6}
```
- Node tag `[bcm]`/`[esp]` comes first ✓
- Timestamp uses `%b %d, %Y %H:%M:%S` format ✓
- Single-field: `{name: value}` ✓
- Multi-field: `{name: field=value; field=value; ...}` with semicolons ✓

### F8 — [INFO] Plan test strategy example is inconsistent with implementation
The plan (iteration-4.md, lines 106–112) shows:
```
May 16, 2026 14:30:01: [bcm] {temperature: 22.5}
```
(timestamp-first, node-second) and uses commas for multi-field separators.

The implementation outputs `[bcm] May 16, 2026 14:30:01: {temperature: 22.5}` (node-first) with semicolons. **The implementation is correct** — it matches the user requirement. The plan's test strategy example was simply outdated/inconsistent.

### F9 — [CRITICAL, Pre-existing] test_integration.cpp will not compile
**Not in Iteration 4 scope, but blocks the test suite.**

`tests/test_integration.cpp` uses the old API that Iteration 3 replaced:
- Uses `lpipe::InterfaceConfig` — struct no longer defined in any header
- Uses `lpipe::Role::Sender` / `lpipe::Role::Receiver` — replaced by `Role::Owner` / `Role::Reader`
- Calls `ep.role(index)` with an index parameter — new API is `role()` with no parameters
- Uses old 3-arg `Endpoint(configs, count, shm_name)` constructor — replaced by 4-arg `Endpoint(defs, count, role, shm_name)`

This file will fail to compile with `-Wall -Wextra -Wpedantic`. It is still enabled in `tests/CMakeLists.txt` (line 11).

### F10 — [LOW, Pre-existing] test_generated.cpp is stale
**Not in Iteration 4 scope, but worth noting.**

`tests/test_generated.cpp` includes `"lpipe_gen_all.hpp"` — the old generic filename. With config-specific naming, this file should include `"lpipe_gen_hvac_all.hpp"` or `"lpipe_gen_ego_all.hpp"` and reference `lpipe_gen_hvac::` / `lpipe_gen_ego::` namespaces. It references `lpipe_gen::vehicle_state` and `lpipe_gen::diagnostics` which belong to an old config.

**Mitigated:** It is commented out in `tests/CMakeLists.txt` (line 10), so it will not break the build.

### F11 — [LOW, Pre-existing] bench_throughput.cpp uses old API
**Not in Iteration 4 scope.**

`benchmarks/bench_throughput.cpp` (lines 107, 138) uses `lpipe::InterfaceConfig` which no longer exists. Benchmarks are disabled by default (`LPIPE_BUILD_BENCHMARKS OFF`), so this won't break a standard build.

---

## Risk Assessment for Future Iterations

| Risk | Severity | Notes |
|------|----------|-------|
| Test suite won't compile | **HIGH** | `test_integration.cpp` needs full rewrite to new Owner/Reader API |
| `test_generated.cpp` stale | LOW | Commented out; needs update when re-enabled |
| Benchmarks won't compile | LOW | Disabled by default |
| Shared memory name conflicts | LOW | Examples use `/lpipe_hvac` and `/lpipe_ego`; tests use unique `/lpipe_test_*` prefixes — no conflict |
| Multi-config include collision | NONE | Config-specific filenames (`lpipe_gen_hvac_all.hpp`, `lpipe_gen_ego_all.hpp`) eliminate `#pragma once` collisions |

---

## Recommendations

1. **No changes needed for Iteration 4 artifacts** — all scoped files are correct.
2. **Before Iteration 5:** Update `test_integration.cpp` to use the new `Endpoint(defs, count, role, shm_name)` API with `Role::Owner`/`Role::Reader`. This is the highest-priority blocker.
3. **Before re-enabling `test_generated`:** Update it to test against hvac or ego generated headers with config-specific namespaces.
