# Integrating lpipe into Your Application

## Table of Contents
* [Recommended Workflow](#recommended-workflow)
* [Prerequisites](#prerequisites)
* [Compile-Time Options](#compile-time-options)
* [API Usage Patterns](#api-usage-patterns)
* [Limitations](#limitations)
* [Troubleshooting](#troubleshooting)

---

## Recommended Workflow

### 1. Add lpipe as a Git Submodule

```bash
cd your-app-repo/
git submodule add https://github.com/your-org/lpipe.git third_party/lpipe
git submodule update --init --recursive
```

Your project structure will look like:

```
your-app/
├── CMakeLists.txt
├── src/
│   └── main.cpp
├── config/
│   └── my_service.json
└── third_party/
    └── lpipe/
        ├── CMakeLists.txt
        ├── include/
        ├── src/
        ├── scripts/
        └── templates/
```

### 2. CMake Integration

In your application's `CMakeLists.txt`, add lpipe as a subdirectory:

```cmake
cmake_minimum_required(VERSION 3.25)
project(my_app LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Add lpipe ---
add_subdirectory(third_party/lpipe)

# --- Your code generation (using lpipe's built-in helper) ---
lpipe_generate_headers(generate_my_attributes
    ${CMAKE_SOURCE_DIR}/config/my_service.json
    ${CMAKE_BINARY_DIR}/my_gen
)

# --- Your application ---
add_executable(my_app src/main.cpp)
target_link_libraries(my_app PRIVATE lpipe_core)
target_include_directories(my_app PRIVATE ${CMAKE_BINARY_DIR}/my_gen)
add_dependencies(my_app generate_my_attributes)
```

> **`lpipe_generate_headers()`** is a convenience function defined in lpipe's top-level
> CMakeLists.txt. It creates a custom target that runs the codegen script with all
> necessary file dependencies. The function is idempotent — calling it twice with the
> same target name is safe. It uses incremental builds (skips when inputs unchanged).

### 3. Define Your Attributes

Create `config/my_service.json`:

```json
{
  "version": "1",
  "name": "my_service",
  "attributes": [
    {
      "name": "sensor_data",
      "max_records": 128,
      "fields": [
        { "name": "temperature", "type": "float32" },
        { "name": "pressure",    "type": "float32" },
        { "name": "status",      "type": "uint8" }
      ]
    },
    {
      "name": "control_cmd",
      "max_records": 64,
      "fields": [
        { "name": "target_rpm",  "type": "uint32" },
        { "name": "mode",        "type": "uint8" }
      ]
    }
  ]
}
```

The `"name"` field becomes the shared memory name: `/lpipe_my_service`.

The code generator produces:
```
my_gen/
├── lpipe_gen_sensor_data.hpp        # sensor_data struct + AttributeDef
├── lpipe_gen_control_cmd.hpp        # control_cmd struct + AttributeDef
├── lpipe_gen_my_service_layout.hpp  # kAllAttributeDefs, kTotalShmSize, kShmName, offsets
└── lpipe_gen_my_service_all.hpp     # Umbrella include
```

### 4. Write Application Code

#### Provider Process

```cpp
// src/provider.cpp
#include "lpipe_gen_my_service_all.hpp"

int main() {
    lpipe_gen_my_service::Provider provider;

    for (int i = 0; i < 100; i++) {
        lpipe_gen_my_service::sensor_data data{};
        data.temperature = 20.0f + (i * 0.1f);
        data.pressure    = 1013.25f;
        data.status      = static_cast<uint8_t>(i % 4);

        lpipe_gen_my_service::control_cmd cmd{};
        cmd.target_rpm = 1500 + i * 10;
        cmd.mode       = static_cast<uint8_t>(i % 3);

        provider.write_sensor_data(data);
        provider.write_control_cmd(cmd);
        std::this_thread::yield();
    }

    return 0;
}
```

#### Consumer Process

```cpp
// src/consumer.cpp
#include "lpipe_gen_my_service_all.hpp"

int main() {
    lpipe_gen_my_service::Consumer consumer;

    int received = 0;
    while (received < 100) {
        lpipe_gen_my_service::sensor_data data{};
        auto err = consumer.read_sensor_data(data);

        if (err == lpipe::Error::BufferEmpty) {
            std::this_thread::yield();
            continue;
        }
        if (err != lpipe::Error::Ok) {
            fprintf(stderr, "read failed: %s\n", lpipe::error_string(err));
            return 1;
        }

        printf("temp=%.1f pressure=%.1f status=%u\n",
               data.temperature, data.pressure, data.status);

        lpipe_gen_my_service::control_cmd cmd{};
        err = consumer.read_control_cmd(cmd);
        if (err == lpipe::Error::Ok) {
            printf("target_rpm=%u mode=%u\n", cmd.target_rpm, cmd.mode);
        }

        received++;
    }

    return 0;
}
```

### 5. Build and Run

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make

# Run Provider first (creates shared memory)
./my_provider_app &

# Run Consumer second
./my_consumer_app
```

### 6. Multi-Service Consumer

To read from multiple services in one process, use multiple generated wrapper instances:

```cpp
// Read from hvac and ego simultaneously
#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_ego_all.hpp"

lpipe_gen_hvac::Consumer hvac;
lpipe_gen_ego::Consumer ego;

while (true) {
    lpipe_gen_hvac::temperature temp{};
    if (hvac.read_temperature(temp) == lpipe::Error::Ok) {
        printf("Temperature: %.1f\n", temp.value);
    }

    lpipe_gen_ego::wheel_speeds ws{};
    if (ego.read_wheel_speeds(ws) == lpipe::Error::Ok) {
        printf("Wheel speeds: fl=%.1f fr=%.1f rl=%.1f rr=%.1f\n",
               ws.fl, ws.fr, ws.rl, ws.rr);
    }
}
```

Note: Each config generates its own set of headers in a separate output directory. Use `lpipe_generate_headers()` for each config and add all generated directories to your include path (e.g. `target_include_directories(my_app PRIVATE ${CMAKE_BINARY_DIR}/hvac_gen ${CMAKE_BINARY_DIR}/ego_gen)`).

## Prerequisites

- **GCC 9+** (or any C++17 compiler with lock-free `std::atomic`)
- **CMake 3.25+**
- **Python 3.7+**
- **Linux** (POSIX shared memory; `fcntl` byte-range locking)

## Compile-Time Options

| Option | Default | Description |
|--------|---------|-------------|
| `CMAKE_BUILD_TYPE` | (empty) | Set to `Release` for optimized builds (`-O3 -march=native`) |
| `LPIPE_BUILD_EXAMPLES` | `ON` | Build example applications |
| `LPIPE_BUILD_TESTS` | `ON` | Build and enable test suite |
| `LPIPE_BUILD_BENCHMARKS` | `OFF` | Build benchmarks (needs Google Benchmark) |
| `LPIPE_NO_FCNTL_LOCK` | (not set) | Skip fcntl lock check; see note below |

## API Usage Patterns

### Generated Wrappers (type-safe, no indices) — Recommended

```cpp
#include "lpipe_gen_hvac_typed.hpp"
#include "lpipe/error.hpp"

lpipe_gen_hvac::Provider provider;

lpipe_gen_hvac::temperature temp{};
temp.value = 22.5f;
provider.write_temperature(temp);                    // compile-time type checking
provider.write_temperature(std::move(temp));         // rvalue overload

lpipe_gen_hvac::Consumer consumer;
auto ptr = consumer.read_temperature_ptr();          // smart pointer
if (ptr) { printf("%.1f\n", ptr->value); }
```

### Name-Based Access (via internal classes)

The internal `lpipe::internal::Provider` and `lpipe::internal::Consumer` support runtime name-based lookups. These are typically used by advanced applications or when generated wrappers are not available:

```cpp
#include "lpipe/internal.hpp"

lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
provider.write_by_name("temperature", temp);      // write by name (runtime lookup)

lpipe::internal::Consumer consumer(lpipe_gen_hvac::kServiceConfig);
consumer.read_by_name("humidity", hum);           // read by name
```

Generated wrappers are preferred for most use cases — they provide compile-time type safety and avoid the runtime name lookup overhead.

### Smart Pointer Read

```cpp
// Via generated wrapper
auto ptr = consumer.read_temperature_ptr();
if (ptr) {
    printf("Temperature: %.1f\n", ptr->value);
}

// Via internal Provider/Consumer with discriminated error
lpipe::Error err;
auto ptr = provider.read_ptr<lpipe_gen_hvac::temperature>(0, &err);
if (!ptr) {
    if (err == lpipe::Error::BufferEmpty) { /* no data yet */ }
}
```

> **Lifetime Warning**: The generated wrapper classes (`lpipe_gen_*::Provider` / `lpipe_gen_*::Consumer`) own the underlying `lpipe::internal::Provider` / `lpipe::internal::Consumer` via `std::unique_ptr`. They are default-constructed (owning, uses `kServiceConfig` from the generated layout header) or constructed from a reference to an existing `lpipe::internal::Provider`/`lpipe::internal::Consumer` (non-owning, for testing). When using the non-owning reference constructor, the internal object must outlive the wrapper.

> **Note on `read_ptr_by_name`**: Returns `nullptr` on error (BufferEmpty, CounterMismatch, or unknown name). For discriminated error handling, use `read(index, T&, ...)` which returns a detailed `Error` code, or the `read_ptr(index, Error* out_err, ...)` overload.

### Choosing Between Reference and Smart Pointer APIs

lpipe provides two read interfaces:

| API | Allocation | Use When |
|-----|-----------|----------|
| `read(attr, data)` — reference | **Zero** (stack variable) | Hot paths, real-time loops, high-frequency polling |
| `read_ptr()` — `unique_ptr` | **Heap** per call (`make_unique`) | Occasional reads, convenience, transferring ownership across scope boundaries |

**Recommendation**: Prefer the reference API (`read()`) in performance-critical code. It performs a single `memcpy` from shared memory into your stack variable with zero heap allocation. Use `read_ptr()` only when you need the convenience of automatic memory management or when passing data to code that expects smart pointers.

> **Important**: `read_ptr()` allocates fresh heap memory on every call. At 1 MHz polling, this would allocate and free one million times per second. Always use `read()` for tight loops.

### Multi-Service Consumer (via generated wrappers)

```cpp
#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_ego_all.hpp"

lpipe_gen_hvac::Consumer hvac;
lpipe_gen_ego::Consumer ego;

while (true) {
    lpipe_gen_hvac::temperature temp{};
    if (hvac.read_temperature(temp) == lpipe::Error::Ok) {
        printf("Temp: %.1f\n", temp.value);
    }
    lpipe_gen_ego::wheel_speeds ws{};
    if (ego.read_wheel_speeds(ws) == lpipe::Error::Ok) {
        printf("Speed: fl=%.1f\n", ws.fl);
    }
}
```

## Limitations

* On Linux, `fcntl()` advisory locks on `/dev/shm` files (backed by `tmpfs`) may be silently ignored on some kernel versions. If you observe duplicate Provider processes starting without `ShmLockFailed`, define `LPIPE_NO_FCNTL_LOCK` at compile time and rely on operational discipline (only one Provider per config).

## Troubleshooting

| Problem | Solution |
|---------|----------|
| `lpipe_gen_my_service_all.hpp not found` | Ensure `add_dependencies` is set and generated dir is in `target_include_directories` |
| `ShmCreateFailed` | Check that `/dev/shm` is mounted and has enough space |
| `ShmLockFailed` | Another process is already the Provider for this config. Kill it or use a different config name |
| `LayoutMismatch` | Both processes must use the same JSON config. Regenerate headers and rebuild |
| `AccessDenied` | The Consumer endpoint cannot write. Only Providers can write attributes |
| Stale `/dev/shm/lpipe_*` segments | Remove manually: `rm /dev/shm/lpipe_*` or use `tools/lpipe_cleanup.cpp` |
