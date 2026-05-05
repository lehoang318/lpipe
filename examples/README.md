# Examples

Two processes communicating via shared memory using lpipe. Each process is both a sender and a receiver on different interfaces.

## Interface Roles

| Interface | Process A | Process B |
|-----------|-----------|-----------|
| `vehicle_state` (itf0) | **Sender** | Receiver |
| `diagnostics` (itf1) | Receiver | **Sender** |

## Interaction Flow

```mermaid
sequenceDiagram
    participant A as Process A
    participant B as Process B

    A->>A: Create /lpipe_example shm (sender on itf0)
    A->>B: Write 10 vehicle_state records (via shared memory)
    B->>B: Open existing shm (receiver on itf0)
    B->>B: Read 10 vehicle_state records
    B->>A: Write 10 diagnostics records (via shared memory)
    A->>A: Read 10 diagnostics records
    Note over A,B: Both processes exit after all records exchanged
```

## Build

The examples are built by default when you build the project:

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make
```

The executables will be at:
- `build/examples/example_endpoint_A`
- `build/examples/example_endpoint_B`

## Run

**Process A must start first** — it creates the shared memory region as the sender on interface 0.

### Terminal 1 — Process A

```bash
cd build
./examples/example_endpoint_A
```

### Terminal 2 — Process B

```bash
cd build
./examples/example_endpoint_B
```

### Expected Output

**Process A** writes 10 `vehicle_state` records (speed, gear, rpm, flags), then waits to read 10 `diagnostics` records from Process B.

**Process B** reads the 10 `vehicle_state` records from Process A, then writes 10 `diagnostics` records (error_code, severity, message).

Both processes exit after all records are exchanged.

## How It Works

1. **Shared memory creation**: Process A is the sender on the first interface (`vehicle_state`), so it creates the `/lpipe_example` shared memory region via `ShmRegion::CreateOrOpen`.
2. **Layout initialization**: Process A writes `ShmHeader` and `InterfaceDesc` entries for both interfaces, then sets `initialized = 1` with a release fence.
3. **Process B opens**: Process B opens the existing shm, spin-waits for `initialized == 1`, then validates that its compile-time interface definitions match the shared memory descriptors.
4. **Data exchange**: Both processes use `Endpoint::write()` and `Endpoint::read()` on their respective interfaces. The underlying circular buffers are lock-free SPSC with acquire/release memory ordering.
5. **Cleanup**: When both processes exit, their `Endpoint` destructors release fcntl locks and the `ShmRegion` destructor (on the creating process) calls `shm_unlink`.

## Source Files

| File | Description |
|------|-------------|
| `endpoint_A_example.cpp` | Process A: sends `vehicle_state`, receives `diagnostics` |
| `endpoint_B_example.cpp` | Process B: receives `vehicle_state`, sends `diagnostics` |
| `CMakeLists.txt` | Build targets for both examples |

## Config

The examples use `config/example_interfaces.json` which defines:

- **`vehicle_state`**: `speed_mps` (float32), `gear` (uint8), `rpm` (uint32), `flags` (uint8) — 64 max records
- **`diagnostics`**: `error_code` (uint32), `severity` (uint8), `message` (bytes[512]) — 128 max records

To modify the interfaces, edit the JSON config and rebuild. The `generate_lpipe` CMake target automatically regenerates headers from the config.
