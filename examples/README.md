# Examples — Three-Process Service-Oriented Demo

Three independent processes communicating via shared memory using lpipe.
Each process serves a specific ECU role in a simplified vehicle architecture.

## Process Roles

| Process | Config Provider | Attributes Written | Role |
|---------|----------------|-------------------|------|
| `bcm_example` | hvac (Body Control Module) | temperature, humidity, air_quality | Provider |
| `esp_example` | ego (Electronic Stability Program) | wheel_speeds, brake_states | Provider |
| `ivi_example` | — | — | Consumer (both configs) |

## Interaction Flow

```mermaid
sequenceDiagram
    participant BCM as bcm_example (Provider: hvac)
    participant ESP as esp_example (Provider: ego)
    participant IVI as ivi_example (Consumer)

    Note over BCM: Creates /lpipe_hvac shm
    Note over ESP: Creates /lpipe_ego shm
    Note over IVI: Opens both /lpipe_hvac and /lpipe_ego

    loop Every 100ms
        BCM->>BCM: write temperature, humidity, air_quality
    end

    loop Every 50ms
        ESP->>ESP: write wheel_speeds, brake_states
    end

    loop Polling
        IVI->>BCM: read temperature, humidity, air_quality
        IVI->>ESP: read wheel_speeds, brake_states
        IVI-->>IVI: Print timestamped data to stdout
    end
```

## Build

Build the entire project (including examples):

```bash
cd build
cmake ..
make bcm_example esp_example ivi_example
```

The executables will be at:
- `build/examples/bcm_example`
- `build/examples/esp_example`
- `build/examples/ivi_example`

## Run

**Start the Provider processes first** — they create the shared memory regions.

### Terminal 1 — BCM (HVAC Provider)

```bash
cd build
./examples/bcm_example
```

### Terminal 2 — ESP (EGO Provider)

```bash
cd build
./examples/esp_example
```

### Terminal 3 — IVI (Consumer)

```bash
cd build
./examples/ivi_example
```

Or run all three in a single terminal:

```bash
cd build
./examples/bcm_example &
./examples/esp_example &
sleep 0.5
timeout 5 ./examples/ivi_example || true
kill %1 %2 2>/dev/null
```

### Expected Output

The IVI prints one line per received message:

```
[esp] May 16, 2026 14:30:01: {wheel_speeds: fl=16.8; fr=16.7; rl=16.7; rr=16.6}
[esp] May 16, 2026 14:30:01: {brake_states: fl=1; fr=0; rl=1; rr=0}
[bcm] May 16, 2026 14:30:01: {temperature: 22.5}
[bcm] May 16, 2026 14:30:01: {humidity: 55.3}
[bcm] May 16, 2026 14:30:01: {air_quality: 42}
```

Each line format:

```
[<node>] <MMM DD, YYYY HH:MM:SS>: {<interface>: <field>=<value>[; <field>=<value>...]}
```

- **Node**: `bcm` for hvac data, `esp` for ego data
- **Timestamp**: formatted with `strftime` using `"%b %d, %Y %H:%M:%S"`
- **Single-field interfaces** (temperature, humidity, air_quality): `{<name>: <value>}`
- **Multi-field interfaces** (wheel_speeds, brake_states): `{<name>: <field>=<value>; <field>=<value>; ...}`

## How It Works

1. **BCM** creates `/lpipe_hvac` shared memory as Provider of the hvac config (3 attributes). It writes temperature (sinusoidal 18–28°C), humidity (cosine 30–70%), and air_quality (0–500 AQI) every 100ms.

2. **ESP** creates `/lpipe_ego` shared memory as Provider of the ego config (2 attributes). It writes wheel_speeds (4x float32 with per-wheel variations) and brake_states (4x uint8 alternating pattern) every 50ms.

3. **IVI** opens both shared memory regions as a Consumer. It polls all 5 attributes in a loop, printing data to stdout with timestamps. When no data is available on any attribute, it sleeps for 10ms before retrying.

4. **BufferFull handling**: Both Owner processes check `write()` return values and log a warning to stderr if a buffer is full, demonstrating proper backpressure handling.

5. **Clean exit**: All three processes install signal handlers for `SIGINT`/`SIGTERM`. When triggered, they exit their main loops and the `Endpoint` destructor handles cleanup (including `shm_unlink` for the last Owner to exit).

## Source Files

| File | Description |
|------|-------------|
| `bcm_example.cpp` | BCM: Provider of hvac config — writes temperature, humidity, air_quality |
| `esp_example.cpp` | ESP: Provider of ego config — writes wheel_speeds, brake_states |
| `ivi_example.cpp` | IVI: Consumer of both hvac and ego — polls and prints data |
| `CMakeLists.txt` | Build targets for all three examples |

## Configuration

The examples use two independent config files:
- `examples/config/hvac.json` — defines `temperature` (float32), `humidity` (float32), `air_quality` (uint32)
- `examples/config/ego.json` — defines `wheel_speeds` (4× float32), `brake_states` (4× uint8)

Each config generates its own namespace and umbrella header, allowing the IVI to include both in the same translation unit without collisions.
