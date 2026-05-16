# Iteration 4 Findings — 2026-05-16 Review

## Critical

### C1. IVI example multi-config include approach is fragile (§4.3)
**Section**: §4.3 (ivi_example.cpp), lines 159-179
**Issue**: The IVI example includes headers from two different generated directories:
```cpp
#include "lpipe_gen_all.hpp"    // from generated/hvac/
#include "lpipe_gen_wheel_speeds.hpp"
#include "lpipe_gen_brake_states.hpp"
#include "lpipe_gen_layout.hpp"  // from ego
```
With CMake include directories specified as:
```cmake
target_include_directories(example_ivi PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego)
```
The problem is that `#include "lpipe_gen_layout.hpp"` will resolve to the FIRST matching file in the include path — if `generated/hvac/lpipe_gen_layout.hpp` is found first, it will be included instead of `generated/ego/lpipe_gen_layout.hpp`. Since both files use `#pragma once`, including the wrong one will silently give the hvac layout constants instead of the ego layout constants. The per-interface headers (`lpipe_gen_wheel_speeds.hpp`, `lpipe_gen_brake_states.hpp`) are unique filenames so they won't collide — but `lpipe_gen_layout.hpp` DOES collide.

**Recommendation**: Either (a) rename the layout header to include the config name (e.g., `lpipe_gen_ego_layout.hpp`), or (b) use explicit relative includes with the directory prefix (e.g., `#include "ego/lpipe_gen_layout.hpp"`), or (c) have the IVI example only include the per-interface headers and define the layout constants separately. This is a real compile-time correctness bug in the proposed example.

## Major

### M1. IVI example doesn't actually include hvac's per-interface headers (§4.3)
**Section**: §4.3, line 161
**Issue**: The comment says "We include hvac's all.hpp" and then individually includes ego headers. The `lpipe_gen_all.hpp` from hvac includes `lpipe_gen_temperature.hpp`, `lpipe_gen_humidity.hpp`, `lpipe_gen_air_quality.hpp`, and `lpipe_gen_layout.hpp`. So hvac's per-interface types ARE available. But then ego's individual headers need `lpipe/common.hpp` and `lpipe/circular_buffer.hpp` which are included from each per-interface template. This should work. However, the `lpipe_gen_layout.hpp` from hvac defines `kInterfaceCount`, `kAllInterfaceDefs`, `kTotalShmSize`, and offset constants — all in `namespace lpipe_gen_hvac`. If the ego `lpipe_gen_layout.hpp` is NOT included (due to the collision issue in C1), the ego-specific constants (`lpipe_gen_ego::kInterfaceCount`, etc.) won't be available.
**Severity**: Major — the example would fail to compile or use wrong constants.

### M2. BCM example doesn't handle `BufferFull` or error checking after write (§4.1)
**Section**: §4.1 (bcm_example.cpp), lines 52-56
**Issue**: The BCM example writes to the endpoint with `ep.write(0, temp)` but doesn't check the return value. If the ring buffer fills up (e.g., no Reader consuming data), the Owner will silently lose data. While this is a simple example, it should at minimum log or handle `Error::BufferFull`. The current examples (endpoint_A_example.cpp) don't check write return values either, but the v2 architecture's error handling strategy (§11) says `BufferFull` is a recoverable error. The example should demonstrate this pattern.

### M3. ESP example has same issue as BCM — no error checking on write (§4.2)
**Section**: §4.2 (esp_example.cpp), lines 129-137
**Issue**: Same as M2 — `ep.write()` return values are not checked.

### M4. CMake dependencies for examples —bcm_example depends on hvac only, esp on ego only, but ivi on both (§4.4)
**Section**: §4.4
**Issue**: The CMake configuration looks correct. However, there's a subtlety: the `bcm_example` and `esp_example` each include exactly one `lpipe_gen_all.hpp`, which resolves unambiguously. The `ivi_example` includes headers from both configs, which requires careful include directory ordering. As specified, the CMake uses `target_include_directories` with both directories, and the header collision issue described in C1 applies here.

### M5. Signal handlers use `volatile sig_atomic_t` — safe for simple flag (§4.1, §4.2, §4.3)
**Section**: All three examples
**Issue**: All three examples use `volatile sig_atomic_t g_running = 1` and a signal handler that sets it to 0. This is a correct and signal-safe pattern. However, the examples use `fprintf(stderr, ...)` in the main loop after the while loop exits. Since `fprintf` is not async-signal-safe, this is only called after the loop exits (not from the signal handler), so it's correct. No issue here.

### M6. `examples/README.md` listed but no content specified (§4.5)
**Section**: §4.5
**Issue**: The plan says "Rewrite to document the new examples" but doesn't provide any content for `examples/README.md`. This should include build instructions, how to run the three examples, and a sequence diagram. The current codebase doesn't have an `examples/README.md` file.

## Minor

### m1. Missing `#include <cmath>` in BCM example
**Section**: §4.1, line 25
**Issue**: The BCM example uses `sinf()` but includes `<cmath>` (line 25), which is correct in C++17. Good.

### m2. IVI example `print_timestamp()` uses `localtime_r` which is POSIX-only (§4.3)
**Section**: §4.3, line 188
**Issue**: The IVI example uses `localtime_r()` which is POSIX-specific. Since the project already requires Linux and POSIX shared memory, this is fine. However, the codecvt header `<clocale>` might be needed for formatting. The example uses `fprintf` which is fine.

### m3. Examples don't demonstrate error handling or crash recovery (§4.1-§4.3)
**Issue**: The examples are simple data-pumping loops that don't demonstrate (a) handling `Error::BufferFull` or `Error::CounterMismatch`, (b) Owner crash and restart, or (c) Reader detecting session_id change. While these are documented in the architecture, the examples should ideally show at least one of these scenarios, even if just in a comment.

### m4. IVI example poll timing (§4.3, line 279)
**Issue**: The IVI example sleeps for 10ms when no data is available. This is a reasonable polling interval but may miss data or cause high CPU usage in a tight loop. Consider using a blocking wait or shorter sleep with backoff. This is fine for an example.