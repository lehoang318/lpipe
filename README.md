# lpipe — Local IPC over POSIX Shared Memory

**lpipe** is a zero-dependency C++17 library for high-performance inter-process communication (IPC) on a single machine. It provides lock-free circular buffers over POSIX shared memory with JSON-defined message interfaces. Communication is one sender to one receiver per interface, with automatic record counters and nanosecond-precision timestamps.

## Prerequisites

- GCC (or any C++17 compiler)
- CMake 3.25+
- Python 3.10+
- POSIX-compliant operating system (Linux, macOS)

## Quick Start

```bash
git clone <repo>
cd lpipe
mkdir build && cd build
cmake ..
make -j
ctest --output-on-failure
```

## Defining an Interface

Create a JSON configuration file describing your message layouts. Example (`examples/config.json`):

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

### Supported Field Types

| Type | Description |
|------|-------------|
| `uint8` | Unsigned 8-bit integer |
| `uint32` | Unsigned 32-bit integer |
| `int32` | Signed 32-bit integer |
| `float32` | IEEE 754 single-precision float |
| `bytes` | Fixed-size byte array (requires `"size": N`) |

### Constraints

- Structs must be flat (no nested fields)
- `max_records >= 1`
- Interface and field names must be valid C identifiers (snake_case recommended)
- `bytes` fields must specify `size`

## Code Generation

Generate C++ headers from your configuration:

```bash
python3 scripts/lpipe_gen.py -i examples/config.json -o generated/
```

This produces:
- `lpipe_gen_<name>.hpp` — one header per interface with the C++ struct and `InterfaceDef`
- `lpipe_gen_all.hpp` — umbrella header including all generated files
- `lpipe_gen_layout.hpp` — array of all `InterfaceDef` entries for the complete layout

## Using the Library

### Sender

```cpp
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"

using namespace lpipe;

LpipeContext ctx;
ctx.InitializeSender("/my_shm", lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces);

auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");

lpipe_gen::VehicleState state{};
state.speed_mps = 12.5f;
state.gear = 3;
state.rpm = 2500;
state.flags = 0x01;

buf.Write(state);
```

### Receiver

```cpp
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"

using namespace lpipe;

LpipeContext ctx;
ctx.InitializeReceiver("/my_shm");

auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");

lpipe_gen::VehicleState state;
uint8_t counter;
uint64_t timestamp;
if (buf.Read(state, &counter, &timestamp) == Error::Ok) {
    // Use state, counter, timestamp...
}
```

## Running the Benchmark

```bash
./benchmark
```

The benchmark sends 1,000,000 records from parent to child process and reports latency (min/avg/max in nanoseconds) and throughput (messages/second).

## Cleaning Up Shared Memory

POSIX shared memory persists until explicitly removed or the system reboots. To clean up:

```bash
ls /dev/shm/
rm /dev/shm/lpipe_*
```

Or use the library's `SharedMemory::Unlink`:

```cpp
SharedMemory::Unlink("/my_shm");
```

## Project Structure

```
lpipe/
├── CMakeLists.txt           # Build configuration
├── examples/
│   ├── config.json          # Interface definition
│   ├── example_sender.cpp   # Sender example
│   └── example_receiver.cpp # Receiver example
├── include/
│   └── lpipe/
│       ├── common.hpp           # Shared types, RecordHeader, Error codes
│       ├── shm.hpp              # SharedMemory and ShmManager
│       ├── sync.hpp             # Spinlock and record state machine
│       ├── circular_buffer.hpp  # CircularBuffer and TypedCircularBuffer
│       └── lpipe.hpp            # LpipeContext (convenience wrapper)
├── scripts/
│   ├── validate.py          # JSON config validator
│   └── lpipe_gen.py         # C++ code generator
├── src/
│   ├── shm.cpp
│   ├── sync.cpp
│   ├── circular_buffer.cpp
│   └── lpipe.cpp
├── templates/
│   └── interface.hpp.in     # Code generation template
├── tests/
│   ├── test_common.hpp
│   ├── test_shm.cpp
│   ├── test_sync.cpp
│   ├── test_circular_buffer.cpp
│   ├── test_generated.cpp
│   ├── test_validate.py
│   ├── integration_test.cpp
│   └── benchmark.cpp
└── docs/
    ├── architecture.md
    └── api.md
```
