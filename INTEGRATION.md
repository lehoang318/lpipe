# Integrating lpipe into Your Application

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
│   └── my_interfaces.json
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
            ${CMAKE_SOURCE_DIR}/config/my_interfaces.json
            ${CMAKE_BINARY_DIR}/my_gen
    COMMENT "Generating lpipe interface headers..."
    DEPENDS
        ${CMAKE_SOURCE_DIR}/config/my_interfaces.json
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

Create `config/my_interfaces.json`:

```json
{
  "version": "1",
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

## 4. Write Application Code

### Process A (sender of sensor_data, receiver of control_cmd)

```cpp
// src/process_a.cpp
#include "lpipe_gen_all.hpp"
#include "lpipe/endpoint.hpp"
#include "lpipe/error.hpp"

#include <cstdio>
#include <thread>

int main() {
    lpipe::InterfaceConfig configs[] = {
        { lpipe_gen::kInterfaceDef_sensor_data,  lpipe::Role::Sender   },
        { lpipe_gen::kInterfaceDef_control_cmd,  lpipe::Role::Receiver },
    };

    lpipe::Endpoint ep(configs, 2, "/lpipe_myapp");

    // Write sensor data
    for (int i = 0; i < 100; i++) {
        lpipe_gen::sensor_data data{};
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

### Process B (receiver of sensor_data, sender of control_cmd)

```cpp
// src/process_b.cpp
#include "lpipe_gen_all.hpp"
#include "lpipe/endpoint.hpp"
#include "lpipe/error.hpp"

#include <cstdio>
#include <thread>

int main() {
    lpipe::InterfaceConfig configs[] = {
        { lpipe_gen::kInterfaceDef_sensor_data,  lpipe::Role::Receiver },
        { lpipe_gen::kInterfaceDef_control_cmd,  lpipe::Role::Sender   },
    };

    lpipe::Endpoint ep(configs, 2, "/lpipe_myapp");

    // Read sensor data
    int received = 0;
    while (received < 100) {
        lpipe_gen::sensor_data data{};
        lpipe::Error err = ep.read(0, data);

        if (err == lpipe::Error::BufferEmpty) {
            std::this_thread::yield();
            continue;
        }
        if (err != lpipe::Error::Ok) {
            fprintf(stderr, "read failed: %s\n", lpipe::error_string(err));
            return 1;
        }

        fprintf(stderr, "temp=%.1f pressure=%.1f status=%u\n",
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

# Run both processes (creator/Process A must start first)
./my_app_process_a &
./my_app_process_b
```

## Compile-Time Options

| Option | Description |
|--------|-------------|
| `LPIPE_NO_FCNTL_LOCK` | Skip fcntl byte-range lock checks. Use only in single-process testing or environments where fcntl locks on shm fds don't work. |
| `CMAKE_BUILD_TYPE=Release` | Enable `-O3 -march=native` optimizations. |

Example:

```bash
cmake .. -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="-DLPIPE_NO_FCNTL_LOCK"
```

## Troubleshooting

| Problem | Solution |
|---------|----------|
| `lpipe_gen_all.hpp not found` | Ensure `add_dependencies(my_app generate_my_interfaces)` is set and `${CMAKE_BINARY_DIR}/my_gen` is in `target_include_directories` |
| `ShmCreateFailed` | Check that `/dev/shm` is mounted and has enough space (`df -h /dev/shm`) |
| `ShmLockFailed` | Another process is already the sender for this interface. Kill it or use a different shm name |
| `LayoutMismatch` | Both processes must use the same JSON config. Regenerate headers and rebuild |
| Stale `/dev/shm/lpipe_*` segments | Remove manually: `rm /dev/shm/lpipe_*` or use `tools/lpipe_cleanup.cpp` |

## Notes

- **Startup order**: The process that is Sender on the first interface (interface 0) must start first. It creates the shared memory. The other process opens it with exponential backoff.
- **Shared memory name**: Must start with `/` (e.g., `/lpipe_myapp`). Both processes must use the same name.
- **Cleanup**: The creating process's `ShmRegion` destructor calls `shm_unlink`. If a process crashes, the segment remains until manually cleaned up.
