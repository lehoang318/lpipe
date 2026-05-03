# Iteration 2: Python Code Generation, Template Rendering, CMake Integration

## Objective
Build the code generation pipeline that transforms validated JSON into C++ headers, integrate it into CMake, provide typed buffer wrappers, and verify everything compiles and runs against the core library from Iteration 1.

## Deliverables (Files to Create/Modify)

```
templates/interface.hpp.in                      (new)
scripts/lpipe_gen.py                            (new)
include/lpipe/circular_buffer.hpp               (modify: add TypedCircularBuffer)
include/lpipe/lpipe.hpp                         (new)
examples/config.json                            (new)
examples/example_sender.cpp                     (new)
examples/example_receiver.cpp                   (new)
tests/test_generated.cpp                        (new)
CMakeLists.txt                                  (modify)
```

## Dependencies
- **Iteration 1 must be complete and all tests passing.** The code generator produces headers that include `lpipe/common.hpp`, `lpipe/circular_buffer.hpp`, and `lpipe/lpipe.hpp`.

## Detailed Tasks

### Task 2.1: Template Block (`templates/interface.hpp.in`)

Create `templates/interface.hpp.in` as a Python `string.Template` source file. It will be consumed by `lpipe_gen.py`.

Content:
```
#pragma once
#include <cstdint>
#include <cstddef>
#include "lpipe/common.hpp"
#include "lpipe/circular_buffer.hpp"

namespace lpipe_gen {

struct ${struct_name} {
${field_declarations}
};

constexpr lpipe::InterfaceDef kInterface_${const_name} = {
    "${interface_name}",
    ${max_records},
    sizeof(${struct_name}),
    alignof(${struct_name})
};

using ${struct_name}Buffer = lpipe::TypedCircularBuffer<${struct_name}>;

} // namespace lpipe_gen
```

### Task 2.2: Code Generator (`scripts/lpipe_gen.py`)

Create `scripts/lpipe_gen.py` with the following exact behavior:

**CLI:**
```bash
python3 scripts/lpipe_gen.py -i <input.json> -o <output_directory>
```
- `-i/--input`: path to validated JSON config (required).
- `-o/--output`: path to output directory for generated headers (required).
- On success: prints nothing, exits 0, and writes files to output directory.
- On failure: prints error to stderr, exits 1.

**Implementation steps:**
1. Import `argparse`, `json`, `os`, `sys`, `string`.
2. Import `validate` from `scripts/validate.py` (reuse validation from Iteration 1).
3. Read and parse JSON, then call `validate.validate_config(path)` (or inline the logic if the API differs).
4. Ensure output directory exists (`os.makedirs`).
5. For each interface in `interfaces`:
   - `struct_name`: PascalCase conversion of `name`. E.g., `vehicle_state` -> `VehicleState`.
   - `const_name`: `SCREAMING_SNAKE_CASE` of `name`. E.g., `vehicle_state` -> `VEHICLE_STATE`.
   - `interface_name`: original `name`.
   - `max_records`: as-is.
   - `field_declarations`: render each field to a C++ member declaration with 4-space indentation:
     - `uint8`  -> `    uint8_t ${field_name};`
     - `uint32` -> `    uint32_t ${field_name};`
     - `int32`  -> `    int32_t ${field_name};`
     - `float32`-> `    float ${field_name};`
     - `bytes`  -> `    uint8_t ${field_name}[${size}];`
   - Join field declarations with `\n`.
   - Read `templates/interface.hpp.in`.
   - Use `string.Template` to substitute variables.
   - Write to `output_directory/lpipe_gen_${interface_name}.hpp`.
6. Generate master include file `output_directory/lpipe_gen_all.hpp`:
   - Contains `#pragma once` and one `#include "lpipe_gen_${name}.hpp"` per interface.
7. Generate layout metadata file `output_directory/lpipe_gen_layout.hpp`:
   ```cpp
   #pragma once
   #include <cstddef>
   #include "lpipe/common.hpp"
   ${includes}

   namespace lpipe_gen {
   inline constexpr size_t kNumInterfaces = ${num_interfaces};
   inline constexpr lpipe::InterfaceDef kInterfaces[kNumInterfaces] = {
   ${interface_def_entries}
   };
   } // namespace lpipe_gen
   ```
   - `${includes}`: one line per interface: `#include "lpipe_gen_${name}.hpp"`
   - `${interface_def_entries}`: one entry per interface, e.g., `    lpipe_gen::kInterface_VEHICLE_STATE,`

**Naming conversion helpers (pseudocode, implement in Python):**
```python
def to_pascal_case(snake: str) -> str:
    return ''.join(word.capitalize() for word in snake.split('_'))

def to_screaming_snake_case(snake: str) -> str:
    return snake.upper()
```

**Assumption:** Interface names are valid snake_case C identifiers. The generator does not sanitize beyond PascalCase conversion.

### Task 2.3: Typed Circular Buffer (`include/lpipe/circular_buffer.hpp`)

Add the following template class to `include/lpipe/circular_buffer.hpp` inside `namespace lpipe`:

```cpp
template <typename T>
class TypedCircularBuffer {
public:
    TypedCircularBuffer() = default;
    TypedCircularBuffer(const TypedCircularBuffer&) = delete;
    TypedCircularBuffer& operator=(const TypedCircularBuffer&) = delete;
    TypedCircularBuffer(TypedCircularBuffer&&) = default;
    TypedCircularBuffer& operator=(TypedCircularBuffer&&) = default;
    bool Init(const InterfaceMetadata* meta, void* shm_base) {
        if (!meta || !shm_base) return false;
        uint8_t* data = reinterpret_cast<uint8_t*>(shm_base) + meta->data_offset;
        return base_.Init(data, meta->max_records, meta->record_size, meta->user_struct_offset_in_record);
    }
    Error Write(const T& data) {
        static_assert(sizeof(T) <= 65536, "User struct too large");
        return base_.Write(&data);
    }
    Error Read(T& data, uint8_t* out_counter = nullptr, uint64_t* out_timestamp = nullptr) {
        uint8_t counter = 0;
        uint64_t ts = 0;
        Error e = base_.Read(&data, &counter, &ts);
        if (e == Error::Ok) {
            if (out_counter) *out_counter = counter;
            if (out_timestamp) *out_timestamp = ts;
        }
        return e;
    }
    Error TryWrite(const T& data) { return base_.TryWrite(&data); }
    Error TryRead(T& data, uint8_t* out_counter = nullptr, uint64_t* out_timestamp = nullptr) {
        uint8_t counter = 0;
        uint64_t ts = 0;
        Error e = base_.TryRead(&data, &counter, &ts);
        if (e == Error::Ok) {
            if (out_counter) *out_counter = counter;
            if (out_timestamp) *out_timestamp = ts;
        }
        return e;
    }
    uint32_t max_records() const { return base_.max_records(); }
    uint32_t record_size() const { return base_.record_size(); }
private:
    CircularBuffer base_;
};
```

### Task 2.4: High-Level Context API (`include/lpipe/lpipe.hpp`)

Create `include/lpipe/lpipe.hpp`:

```cpp
#pragma once
#include <cstring>
#include <unordered_map>
#include <string>
#include <memory>
#include "lpipe/common.hpp"
#include "lpipe/shm.hpp"
#include "lpipe/circular_buffer.hpp"

namespace lpipe {

class LpipeContext {
public:
    // Sender initializes shared memory with the given interface definitions.
    bool InitializeSender(const char* shm_name, const InterfaceDef* defs, size_t num_defs);
    // Receiver attaches to existing shared memory.
    bool InitializeReceiver(const char* shm_name);
    // Lookup metadata by interface name.
    const InterfaceMetadata* FindInterface(const char* name) const;
    void* Base() const { return manager_.Base(); }
    // Get a raw CircularBuffer for an interface.
    CircularBuffer* GetBuffer(const char* name);
    // Get a typed buffer. Caller must ensure T matches the interface's user struct.
    template <typename T>
    TypedCircularBuffer<T>* GetTypedBuffer(const char* name) {
        const InterfaceMetadata* meta = FindInterface(name);
        if (!meta) return nullptr;
        auto key = std::string(name) + ":" + typeid(T).name();
        auto it = typed_buffers_.find(key);
        if (it != typed_buffers_.end()) {
            return static_cast<TypedCircularBuffer<T>*>(it->second.get());
        }
        auto buf = std::make_unique<TypedCircularBuffer<T>>();
        if (!buf->Init(meta, Base())) return nullptr;
        auto* ptr = buf.get();
        typed_buffers_.emplace(key, std::move(buf));
        return ptr;
    }
private:
    ShmManager manager_;
    std::unordered_map<std::string, std::unique_ptr<CircularBuffer>> buffers_;
    std::unordered_map<std::string, std::unique_ptr<void, void(*)(void*)>> typed_buffers_;
    // NOTE: typed_buffers_ storage is simplified in this plan. A real implementation
    // can use a type-erased custom deleter. For iteration 2, store raw pointers
    // in a map and manage lifetime manually, or use std::unique_ptr<CircularBuffer>
    // and dynamic_cast. Simpler alternative below:
};

} // namespace lpipe
```

**Simpler alternative for `GetTypedBuffer` (recommended for iteration 2):**

Instead of storing typed buffers in the context, just return a stack-friendly helper by value:

```cpp
template <typename T>
TypedCircularBuffer<T> OpenTypedBuffer(const char* name) {
    TypedCircularBuffer<T> buf;
    const InterfaceMetadata* meta = FindInterface(name);
    if (meta && Base()) {
        buf.Init(meta, Base());
    }
    return buf;
}
```

**Decision:** Use the simpler value-returning approach in `LpipeContext` to avoid complex ownership maps.

Revised `include/lpipe/lpipe.hpp`:

```cpp
#pragma once
#include <cstring>
#include <string>
#include "lpipe/common.hpp"
#include "lpipe/shm.hpp"
#include "lpipe/circular_buffer.hpp"

namespace lpipe {

class LpipeContext {
public:
    bool InitializeSender(const char* shm_name, const InterfaceDef* defs, size_t num_defs);
    bool InitializeReceiver(const char* shm_name);
    const InterfaceMetadata* FindInterface(const char* name) const;
    void* Base() const { return manager_.Base(); }
    CircularBuffer OpenBuffer(const char* name);
    template <typename T>
    TypedCircularBuffer<T> OpenTypedBuffer(const char* name) {
        TypedCircularBuffer<T> buf;
        const InterfaceMetadata* meta = FindInterface(name);
        if (meta && Base()) {
            buf.Init(meta, Base());
        }
        return buf;
    }
private:
    ShmManager manager_;
};

} // namespace lpipe
```

And implement `src/lpipe.cpp` (new file) for the non-template methods:

```cpp
#include "lpipe/lpipe.hpp"

namespace lpipe {

bool LpipeContext::InitializeSender(const char* shm_name, const InterfaceDef* defs, size_t num_defs) {
    return manager_.Initialize(shm_name, defs, num_defs);
}

bool LpipeContext::InitializeReceiver(const char* shm_name) {
    return manager_.Attach(shm_name);
}

const InterfaceMetadata* LpipeContext::FindInterface(const char* name) const {
    return manager_.FindInterface(name);
}

CircularBuffer LpipeContext::OpenBuffer(const char* name) {
    CircularBuffer buf;
    const InterfaceMetadata* meta = FindInterface(name);
    if (meta && Base()) {
        buf.Init(reinterpret_cast<uint8_t*>(Base()) + meta->data_offset,
                 meta->max_records, meta->record_size, meta->user_struct_offset_in_record);
    }
    return buf;
}

} // namespace lpipe
```

**Update `CMakeLists.txt`** to add `src/lpipe.cpp` to `lpipe_core` sources.

### Task 2.5: Example Configuration (`examples/config.json`)

Create `examples/config.json`:

```json
{
  "interfaces": [
    {
      "name": "vehicle_state",
      "max_records": 64,
      "fields": [
        {"name": "speed_mps", "type": "float32"},
        {"name": "gear", "type": "uint8"},
        {"name": "rpm", "type": "uint32"},
        {"name": "flags", "type": "uint8"}
      ]
    },
    {
      "name": "diagnostics",
      "max_records": 16,
      "fields": [
        {"name": "error_code", "type": "int32"},
        {"name": "severity", "type": "uint8"},
        {"name": "payload", "type": "bytes", "size": 32}
      ]
    }
  ]
}
```

### Task 2.6: Example Programs

Create `examples/example_sender.cpp`:

```cpp
#include <iostream>
#include <unistd.h>
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"

int main() {
    lpipe::LpipeContext ctx;
    if (!ctx.InitializeSender("/lpipe_example", lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces)) {
        std::cerr << "Failed to initialize sender\n";
        return 1;
    }
    auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
    lpipe_gen::VehicleState state{};
    for (int i = 0; i < 1000; ++i) {
        state.speed_mps = static_cast<float>(i) * 0.5f;
        state.gear = static_cast<uint8_t>((i % 6) + 1);
        state.rpm = 1000 + static_cast<uint32_t>(i * 10);
        state.flags = 0x01;
        auto e = buf.Write(state);
        if (e != lpipe::Error::Ok) {
            std::cerr << "Write error\n";
            return 1;
        }
        usleep(1000);
    }
    return 0;
}
```

Create `examples/example_receiver.cpp`:

```cpp
#include <iostream>
#include <unistd.h>
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"

int main() {
    lpipe::LpipeContext ctx;
    if (!ctx.InitializeReceiver("/lpipe_example")) {
        std::cerr << "Failed to initialize receiver\n";
        return 1;
    }
    auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
    lpipe_gen::VehicleState state{};
    int count = 0;
    while (count < 1000) {
        auto e = buf.TryRead(state);
        if (e == lpipe::Error::Ok) {
            std::cout << "Received: speed=" << state.speed_mps
                      << " gear=" << (int)state.gear
                      << " rpm=" << state.rpm << "\n";
            ++count;
        } else if (e == lpipe::Error::Busy) {
            usleep(100);
        } else {
            std::cerr << "Read error\n";
            return 1;
        }
    }
    return 0;
}
```

### Task 2.7: Generated Code Test (`tests/test_generated.cpp`)

Create `tests/test_generated.cpp`:

```cpp
#include "test_common.hpp"
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"
#include <cstring>

using namespace lpipe;

TEST(generated_struct_size) {
    // vehicle_state: float(4) + uint8(1) + uint32(4) + uint8(1) = 10
    // aligned to 4 -> 12? Actually alignment of float and uint32 is 4.
    // Layout: float speed_mps (4), uint8 gear (1), padding (3), uint32 rpm (4), uint8 flags (1), padding (3)
    // So sizeof should be 16. The test should assert the actual computed size.
    ASSERT_EQ(sizeof(lpipe_gen::VehicleState), 16u);
}

TEST(generated_write_read) {
    const char* name = "/lpipe_test_generated";
    SharedMemory::Unlink(name);
    LpipeContext sender;
    ASSERT_TRUE(sender.InitializeSender(name, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces));
    auto sbuf = sender.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
    lpipe_gen::VehicleState out{};
    out.speed_mps = 55.5f;
    out.gear = 3;
    out.rpm = 3500;
    out.flags = 0xAB;
    ASSERT_EQ(sbuf.Write(out), Error::Ok);
    LpipeContext receiver;
    ASSERT_TRUE(receiver.InitializeReceiver(name));
    auto rbuf = receiver.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
    lpipe_gen::VehicleState in{};
    uint8_t counter = 0;
    uint64_t ts = 0;
    ASSERT_EQ(rbuf.Read(in, &counter, &ts), Error::Ok);
    ASSERT_EQ(in.speed_mps, 55.5f);
    ASSERT_EQ(in.gear, 3u);
    ASSERT_EQ(in.rpm, 3500u);
    ASSERT_EQ(in.flags, 0xABu);
    ASSERT_EQ(counter, 0u);
    ASSERT_TRUE(ts > 0);
    SharedMemory::Unlink(name);
}

TEST(generated_diagnostics_bytes) {
    const char* name = "/lpipe_test_diagnostics";
    SharedMemory::Unlink(name);
    LpipeContext sender;
    ASSERT_TRUE(sender.InitializeSender(name, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces));
    auto sbuf = sender.OpenTypedBuffer<lpipe_gen::Diagnostics>("diagnostics");
    lpipe_gen::Diagnostics out{};
    out.error_code = -42;
    out.severity = 2;
    for (int i = 0; i < 32; ++i) out.payload[i] = static_cast<uint8_t>(i);
    ASSERT_EQ(sbuf.Write(out), Error::Ok);
    LpipeContext receiver;
    ASSERT_TRUE(receiver.InitializeReceiver(name));
    auto rbuf = receiver.OpenTypedBuffer<lpipe_gen::Diagnostics>("diagnostics");
    lpipe_gen::Diagnostics in{};
    ASSERT_EQ(rbuf.Read(in), Error::Ok);
    ASSERT_EQ(in.error_code, -42);
    ASSERT_EQ(in.severity, 2u);
    for (int i = 0; i < 32; ++i) {
        ASSERT_EQ(in.payload[i], static_cast<uint8_t>(i));
    }
    SharedMemory::Unlink(name);
}

int main() {
    std::cout << "test_generated\n";
    RUN_TEST(generated_struct_size);
    RUN_TEST(generated_write_read);
    RUN_TEST(generated_diagnostics_bytes);
    std::cout << "All tests passed.\n";
    return 0;
}
```

### Task 2.8: CMake Integration

Modify `CMakeLists.txt` to add code generation, examples, and the generated test.

Add near the top (after `project`):

```cmake
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(LPIPE_JSON_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/examples/config.json")
set(LPIPE_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY ${LPIPE_GEN_DIR})

add_custom_command(
    OUTPUT
        ${LPIPE_GEN_DIR}/lpipe_gen_all.hpp
        ${LPIPE_GEN_DIR}/lpipe_gen_layout.hpp
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/lpipe_gen.py
            -i ${LPIPE_JSON_CONFIG}
            -o ${LPIPE_GEN_DIR}
    DEPENDS ${LPIPE_JSON_CONFIG} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/lpipe_gen.py
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/validate.py
            ${CMAKE_CURRENT_SOURCE_DIR}/templates/interface.hpp.in
    COMMENT "Generating lpipe headers from ${LPIPE_JSON_CONFIG}"
)

add_custom_target(lpipe_generate DEPENDS
    ${LPIPE_GEN_DIR}/lpipe_gen_all.hpp
    ${LPIPE_GEN_DIR}/lpipe_gen_layout.hpp
)
```

Update `lpipe_core` sources:

```cmake
add_library(lpipe_core STATIC
    src/shm.cpp
    src/sync.cpp
    src/circular_buffer.cpp
    src/lpipe.cpp
)
```

Add include directory for generated headers:

```cmake
target_include_directories(lpipe_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${LPIPE_GEN_DIR}>
    $<INSTALL_INTERFACE:include>
)
```

Add generated test:

```cmake
add_executable(test_generated tests/test_generated.cpp)
add_dependencies(test_generated lpipe_generate)
target_link_libraries(test_generated PRIVATE lpipe_core Threads::Threads)
add_test(NAME test_generated COMMAND test_generated)
```

Add examples:

```cmake
add_executable(example_sender examples/example_sender.cpp)
add_executable(example_receiver examples/example_receiver.cpp)
add_dependencies(example_sender lpipe_generate)
add_dependencies(example_receiver lpipe_generate)
target_link_libraries(example_sender PRIVATE lpipe_core)
target_link_libraries(example_receiver PRIVATE lpipe_core)
```

## Test Commands

```bash
mkdir -p build && cd build
cmake ..
make -j
ctest --output-on-failure
```

## Success Criteria

1. `python3 scripts/lpipe_gen.py -i examples/config.json -o build/generated` runs successfully and produces:
   - `build/generated/lpipe_gen_vehicle_state.hpp`
   - `build/generated/lpipe_gen_diagnostics.hpp`
   - `build/generated/lpipe_gen_all.hpp`
   - `build/generated/lpipe_gen_layout.hpp`
2. Generated headers compile without warnings when included in `test_generated.cpp`, `example_sender.cpp`, and `example_receiver.cpp`.
3. `test_generated` passes: generated struct sizes match expectations; typed write/read works for both `vehicle_state` and `diagnostics` interfaces, including the 32-byte `payload` bytes field.
4. `example_sender` and `example_receiver` compile and can be run manually (receiver must be started after sender initializes shared memory, or sender must be started first).
5. `CMakeLists.txt` rebuilds generated headers automatically when `examples/config.json`, `scripts/lpipe_gen.py`, `scripts/validate.py`, or `templates/interface.hpp.in` changes.
6. No external Python or C++ dependencies are introduced.
