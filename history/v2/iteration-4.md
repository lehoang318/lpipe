# Iteration 4: Examples & Integration

## Goal
Create new example programs demonstrating the service-oriented model. Remove old v1 examples. Update examples documentation and CMake.

## Scope

### 4.1 Create `examples/bcm_example.cpp` — HVAC Owner

The `bcm` node owns the hvac config. It writes temperature, humidity, and air_quality data. **Checks write() return values for BufferFull**.

* Includes `"lpipe_gen_hvac_all.hpp"` (config-specific umbrella include).
* Uses `const lpipe::InterfaceDef defs[]` (InterfaceConfig removed).
* Creates `lpipe::Endpoint ep(defs, 3, lpipe::Role::Owner, ...)`.
* Writes temperature (sinusoidal 18-28 degC), humidity (cosine 30-70%), air_quality (0-500 AQI).
* Checks each `write()` return: logs `"BCM: <name> buffer full, dropping data"` on `BufferFull`.
* Signal handler (`SIGINT`/`SIGTERM`) sets `g_running = 0` for clean exit.
* Sleeps 100ms per tick.

### 4.2 Create `examples/esp_example.cpp` — EGO Owner

The `esp` node owns the ego config. It writes wheel speeds and brake states. **Checks write() return values for BufferFull**.

* Includes `"lpipe_gen_ego_all.hpp"` (config-specific umbrella include).
* Uses `const lpipe::InterfaceDef defs[]` (InterfaceConfig removed).
* Creates `lpipe::Endpoint ep(defs, 2, lpipe::Role::Owner, ...)`.
* wheel_speeds: 4x float32 with small per-wheel variations around base speed.
* brake_states: 4x uint8 with alternating brake pattern.
* Checks each `write()` return: logs `"ESP: <name> buffer full, dropping data"` on `BufferFull`.
* Signal handler for clean exit. Sleeps 50ms per tick.

### 4.3 Create `examples/ivi_example.cpp` — Multi-Config Reader

The `ivi` node reads from both hvac and ego configs and prints data to console with timestamps. **Uses config-specific umbrella includes** — no filename collision.

* Includes both `"lpipe_gen_hvac_all.hpp"` AND `"lpipe_gen_ego_all.hpp"` in the same TU.
  - Because filenames are config-specific, `#pragma once` handles each independently.
* Creates two Endpoints: `hvac_ep` (Reader, hvac config) and `ego_ep` (Reader, ego config).
* Helper `print_timestamp()` formats current time as `"MMM DD, YYYY HH:MM:SS"` using `localtime_r`.
* Polls all 5 interfaces (3 hvac + 2 ego), prints `"[bcm]"` or `"[esp]"` timestamped lines.
* Sleeps 10ms when no data available (all `BufferEmpty`).
* Signal handler for clean exit.

**Design note**: Because generated filenames are now config-specific (`lpipe_gen_hvac_all.hpp`, `lpipe_gen_ego_all.hpp`), including both umbrellas in the same translation unit works correctly — `#pragma once` guards each unique filename independently.

Both include directories are specified via CMake:
```cmake
target_include_directories(example_ivi PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego
)
```

### 4.4 Update `examples/CMakeLists.txt`

```cmake
# Remove old examples
# add_executable(example_endpoint_A ...) — REMOVED
# add_executable(example_endpoint_B ...) — REMOVED

# --- BCM example (Owner of hvac) ---
add_executable(bcm_example bcm_example.cpp)
target_link_libraries(bcm_example PRIVATE lpipe_core)
target_include_directories(bcm_example PRIVATE ${CMAKE_BINARY_DIR}/generated/hvac)
add_dependencies(bcm_example generate_lpipe_hvac)

# --- ESP example (Owner of ego) ---
add_executable(esp_example esp_example.cpp)
target_link_libraries(esp_example PRIVATE lpipe_core)
target_include_directories(esp_example PRIVATE ${CMAKE_BINARY_DIR}/generated/ego)
add_dependencies(esp_example generate_lpipe_ego)

# --- IVI example (Reader of both hvac and ego) ---
add_executable(ivi_example ivi_example.cpp)
target_link_libraries(ivi_example PRIVATE lpipe_core)
target_include_directories(ivi_example PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego
)
add_dependencies(ivi_example generate_lpipe_hvac generate_lpipe_ego)
```

### 4.5 Update `examples/README.md`

Rewrite to document the new examples:

- **bcm_example**: Owner of hvac config — writes temperature, humidity, air_quality in a loop. Run first. Handles `BufferFull` gracefully.
- **esp_example**: Owner of ego config — writes wheel_speeds, brake_states in a loop. Run after (or alongside) bcm. Handles `BufferFull` gracefully.
- **ivi_example**: Reader of both hvac and ego — polls both endpoints and prints timestamped data. Run after both Owners are started.
- Include sequence diagram showing three processes.
- Document build and run instructions.
- Remove old endpoint_A/B documentation.

### 4.6 Cleanup

- Delete `examples/endpoint_A_example.cpp`
- Delete `examples/endpoint_B_example.cpp`

## Test Strategy

### Manual Integration Test:
1. Build the project
2. Run `./bcm_example &` (starts writing hvac data)
3. Run `./esp_example &` (starts writing ego data)
4. Run `./ivi_example` (reads from both, prints to console)
5. Verify ivi outputs timestamped lines like:
   ```
   May 16, 2026 14:30:01: [bcm] {temperature: 22.5}
   May 16, 2026 14:30:01: [bcm] {humidity: 55.3}
   May 16, 2026 14:30:01: [esp] {wheel_speeds: fl=16.8, fr=16.7, rl=16.7, rr=16.6}
   ...
   ```
6. Kill bcm and esp, verify ivi exits gracefully with SIGINT
7. Verify compiles with `-Wall -Wextra -Wpedantic` — no warnings
8. Verify multi-config include works (both umbrellas in same TU without `#pragma once` collision)

### Compile Tests:
- Each example must compile without errors or warnings (`-Wall -Wextra -Wpedantic`)
- IVI example must compile with headers from two different namespaces without collision
- IVI example must compile with both config-specific umbrella includes in the same translation unit

## Output Artifacts
| Artifact | Action |
|----------|--------|
| `examples/bcm_example.cpp` | CREATE |
| `examples/esp_example.cpp` | CREATE |
| `examples/ivi_example.cpp` | CREATE |
| `examples/CMakeLists.txt` | MODIFY (replace old targets with 3 new ones) |
| `examples/README.md` | MODIFY (rewrite for new examples) |
| `examples/endpoint_A_example.cpp` | DELETE |
| `examples/endpoint_B_example.cpp` | DELETE |

## Dependencies
- Iteration 3 (Endpoint API with Owner/Reader roles, InterfaceDef constructor)
- Iteration 2 (generated headers with namespaces, kShmName, config-specific filenames)

## Risk Assessment
- **Low risk**: Examples are standalone files that only use the public API. They serve as integration tests for the library changes.
- **Multi-config include resolved**: The IVI example now uses config-specific umbrella filenames (`lpipe_gen_hvac_all.hpp`, `lpipe_gen_ego_all.hpp`), eliminating the `#pragma once` collision risk that was present in earlier designs.
- The IVI example's dual-config approach (including headers from two generated directories) needs careful CMake setup with both include paths, but the unique filenames make it straightforward.
- **BufferFull handling**: Both Owner examples now check write() return values, demonstrating the proper pattern for handling backpressure.
