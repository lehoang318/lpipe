# Integrating lpipe into Your Application (v2)

This guide shows how to integrate lpipe into a C++ application using a git submodule.

## 1. Add lpipe as a Git Submodule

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

## 2. CMake Integration

In your application's `CMakeLists.txt`, add lpipe as a subdirectory:

```cmake
cmake_minimum_required(VERSION 3.25)
project(my_app LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Add lpipe ---
add_subdirectory(third_party/lpipe)

# --- Your code generation ---
add_custom_target(generate_my_interfaces ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/my_gen
    COMMAND python3 ${CMAKE_SOURCE_DIR}/third_party/lpipe/scripts/lpipe_gen.py
            ${CMAKE_SOURCE_DIR}/config/my_service.json
            ${CMAKE_BINARY_DIR}/my_gen
    COMMENT "Generating lpipe interface headers..."
    DEPENDS
        ${CMAKE_SOURCE_DIR}/config/my_service.json
        ${CMAKE_SOURCE_DIR}/third_party/lpipe/scripts/lpipe_gen.py
        ${CMAKE_SOURCE_DIR}/third_party/lpipe/scripts/schema.py
        ${CMAKE_SOURCE_DIR}/third_party/lpipe/templates/interface_hpp.tmpl
        ${CMAKE_SOURCE_DIR}/third_party/lpipe/templates/layout_hpp.tmpl
        ${CMAKE_SOURCE_DIR}/third_party/lpipe/templates/all_hpp.tmpl
)

# --- Your application ---
add_executable(my_app src/main.cpp)
target_link_libraries(my_app PRIVATE lpipe_core)
target_include_directories(my_app PRIVATE ${CMAKE_BINARY_DIR}/my_gen)
add_dependencies(my_app generate_my_interfaces)
```

## 3. Define Your Interfaces

Create `config/my_service.json`:

```json
{
  "version": "1",
  "name": "my_service",
  "interfaces": [
    {
      "name": "sensor_data",
      "max_records": 128,
      "attributes": [
        { "name": "temperature", "type": "float32" },
        { "name": "pressure",    "type": "float32" },
        { "name": "status",      "type": "uint8" }
      ]
    },
    {
      "name": "control_cmd",
      "max_records": 64,
      "attributes": [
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
├── lpipe_gen_sensor_data.hpp        # sensor_data struct + InterfaceDef
├── lpipe_gen_control_cmd.hpp        # control_cmd struct + InterfaceDef
├── lpipe_gen_my_service_layout.hpp  # kAllInterfaceDefs, kTotalShmSize, kShmName, offsets
└── lpipe_gen_my_service_all.hpp     # Umbrella include
```

## 4. Write Application Code

### Owner Process (writes all interfaces)

```cpp
// src/owner.cpp
#include "lpipe_gen_my_service_all.hpp"
#include "lpipe/endpoint.hpp"
#include "lpipe/error.hpp"

int main() {
    // Build InterfaceDef array — one entry per interface in this config
    const lpipe::InterfaceDef defs[] = {
        lpipe_gen_my_service::kInterfaceDef_sensor_data,
        lpipe_gen_my_service::kInterfaceDef_control_cmd,
    };

    // Owner: creates shm, writes ALL interfaces
    lpipe::Endpoint ep(defs, 2, lpipe::Role::Owner,
                        lpipe_gen_my_service::kShmName);

    for (int i = 0; i < 100; i++) {
        lpipe_gen_my_service::sensor_data data{};
        data.temperature = 20.0f + (i * 0.1f);
        data.pressure    = 1013.25f;
        data.status      = static_cast<uint8_t>(i % 4);

        lpipe::Error err = ep.write(0, data);
        if (err != lpipe::Error::Ok) {
            fprintf(stderr, "write failed: %s\n", lpipe::error_string(err));
            continue;
        }
        std::this_thread::yield();
    }

    return 0;
}
```

### Reader Process (reads all interfaces)

```cpp
// src/reader.cpp
#include "lpipe_gen_my_service_all.hpp"
#include "lpipe/endpoint.hpp"
#include "lpipe/error.hpp"

int main() {
    const lpipe::InterfaceDef defs[] = {
        lpipe_gen_my_service::kInterfaceDef_sensor_data,
        lpipe_gen_my_service::kInterfaceDef_control_cmd,
    };

    // Reader: opens existing shm, reads ALL interfaces
    lpipe::Endpoint ep(defs, 2, lpipe::Role::Reader,
                        lpipe_gen_my_service::kShmName);

    int received = 0;
    while (received < 100) {
        lpipe_gen_my_service::sensor_data data{};
        lpipe::Error err = ep.read(0, data);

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
        received++;
    }

    return 0;
}
```

## 5. Build and Run

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make

# Run Owner first (creates shared memory)
./my_owner_app &

# Run Reader second
./my_reader_app
```

## 6. Multi-Service Reader

To read from multiple services in one process, create multiple `Endpoint` instances:

```cpp
// Read from hvac and ego simultaneously
#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_ego_all.hpp"

const lpipe::InterfaceDef hvac_defs[] = {
    lpipe_gen_hvac::kInterfaceDef_temperature,
    lpipe_gen_hvac::kInterfaceDef_humidity,
    lpipe_gen_hvac::kInterfaceDef_air_quality,
};
lpipe::Endpoint hvac_ep(hvac_defs, 3, lpipe::Role::Reader,
                         lpipe_gen_hvac::kShmName);

const lpipe::InterfaceDef ego_defs[] = {
    lpipe_gen_ego::kInterfaceDef_wheel_speeds,
    lpipe_gen_ego::kInterfaceDef_brake_states,
};
lpipe::Endpoint ego_ep(ego_defs, 2, lpipe::Role::Reader,
                        lpipe_gen_ego::kShmName);

// Poll both endpoints
while (true) {
    lpipe_gen_hvac::temperature temp{};
    if (hvac_ep.read(0, temp) == lpipe::Error::Ok) {
        printf("Temperature: %.1f\n", temp.value);
    }

    lpipe_gen_ego::wheel_speeds ws{};
    if (ego_ep.read(0, ws) == lpipe::Error::Ok) {
        printf("Wheel speeds: fl=%.1f fr=%.1f rl=%.1f rr=%.1f\n",
               ws.fl, ws.fr, ws.rl, ws.rr);
    }
}
```

Note: Each config needs its own include directory (`-I build/generated/hvac -I build/generated/ego`) so the config-specific umbrella header (`lpipe_gen_hvac_all.hpp` vs `lpipe_gen_ego_all.hpp`) resolves correctly.

## Compile-Time Options

| Option | Description |
|--------|-------------|
| `LPIPE_NO_FCNTL_LOCK` | Skip fcntl lock checks. Use only in single-process testing or on systems where fcntl on `/dev/shm` (tmpfs) is unreliable. |
| `CMAKE_BUILD_TYPE=Release` | Enable `-O3 -march=native` optimizations. |

## Troubleshooting

| Problem | Solution |
|---------|----------|
| `lpipe_gen_my_service_all.hpp not found` | Ensure `add_dependencies` is set and generated dir is in `target_include_directories` |
| `ShmCreateFailed` | Check that `/dev/shm` is mounted and has enough space |
| `ShmLockFailed` | Another process is already the Owner for this config. Kill it or use a different config name |
| `LayoutMismatch` | Both processes must use the same JSON config. Regenerate headers and rebuild |
| `AccessDenied` | The Reader endpoint cannot write. Only Owners can write interfaces |
| Stale `/dev/shm/lpipe_*` segments | Remove manually: `rm /dev/shm/lpipe_*` or use `tools/lpipe_cleanup.cpp` |

## Key Changes from v1

- **No per-interface roles**: The `Role` is now per-Endpoint (entire config), not per-interface.
- **`InterfaceConfig` removed**: The Endpoint constructor takes `InterfaceDef*` directly.
- **Config `"name"` required**: The JSON must include a top-level `"name"` field.
- **Owner writes all**: The Owner process writes ALL interfaces in the config.
- **Readers cannot write**: Calling `write()` on a Reader endpoint returns `Error::AccessDenied`.
- **Config-level fcntl lock**: One fcntl lock for the entire config, not per-interface byte-range locks.
- **`LPIPE_VERSION=2`**: `InterfaceMeta` layout changed — v1 and v2 segments are binary-incompatible.
- **`session_id` per interface**: Each interface has its own `session_id` in `InterfaceMeta` (offset 8, after `write_index` and `read_index`). The Owner increments it on restart; Readers detect the change to reset counter tracking.
