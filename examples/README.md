# Examples — Three-Process Service-Oriented Demo

Three independent processes communicating via shared memory using lpipe.
Each process serves a specific ECU role in a simplified vehicle architecture.

## Process Roles

| Process | Config Owner | Interfaces Written | Role |
|---------|-------------|-------------------|------|
| `bcm_example` | hvac (Body Control Module) | temperature, humidity, air_quality | Owner |
| `esp_example` | ego (Electronic Stability Program) | wheel_speeds, brake_states | Owner |
| `ivi_example` | — | — | Reader (both configs) |

## Interaction Flow

```mermaid
sequenceDiagram
    participant BCM as bcm_example (Owner: hvac)
    participant ESP as esp_example (Owner: ego)
    participant IVI as ivi_example (Reader)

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

    Note over BCM,ESP,IVI: All processes exit cleanly on SIGINT/SIGTERM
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

**Start the Owner processes first** — they create the shared memory regions.

### Terminal 1 — BCM (HVAC Owner)

```bash
cd build
./examples/bcm_example
```

### Terminal 2 — ESP (EGO Owner)

```bash
cd build
./examples/esp_example
```

### Terminal 3 — IVI (Reader)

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

1. **BCM** creates `/lpipe_hvac` shared memory as Owner of the hvac config (3 interfaces). It writes temperature (sinusoidal 18–28°C), humidity (cosine 30–70%), and air_quality (0–500 AQI) every 100ms.

2. **ESP** creates `/lpipe_ego` shared memory as Owner of the ego config (2 interfaces). It writes wheel_speeds (4x float32 with per-wheel variations) and brake_states (4x uint8 alternating pattern) every 50ms.

3. **IVI** opens both shared memory regions as a Reader. It polls all 5 interfaces in a loop, printing data to stdout with timestamps. When no data is available on any interface, it sleeps for 10ms before retrying.

4. **BufferFull handling**: Both Owner processes check `write()` return values and log a warning to stderr if a buffer is full, demonstrating proper backpressure handling.

5. **Clean exit**: All three processes install signal handlers for `SIGINT`/`SIGTERM`. When triggered, they exit their main loops and the `Endpoint` destructor handles cleanup (including `shm_unlink` for the last Owner to exit).

## Source Files

| File | Description |
|------|-------------|
| `bcm_example.cpp` | BCM: Owner of hvac config — writes temperature, humidity, air_quality |
| `esp_example.cpp` | ESP: Owner of ego config — writes wheel_speeds, brake_states |
| `ivi_example.cpp` | IVI: Reader of both hvac and ego — polls and prints data |
| `CMakeLists.txt` | Build targets for all three examples |

## Configuration

The examples use two independent config files:
- `config/hvac.json` — defines `temperature` (float32), `humidity` (float32), `air_quality` (uint32)
- `config/ego.json` — defines `wheel_speeds` (4× float32), `brake_states` (4× uint8)

Each config generates its own namespace and umbrella header, allowing the IVI to include both in the same translation unit without collisions.
