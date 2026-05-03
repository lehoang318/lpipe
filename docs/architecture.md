# Architecture

## Shared Memory Layout

The shared memory segment is divided into three regions:

```
+0x0000:  GlobalHeader  (40 bytes, padded to 64)
+0x0040:  InterfaceMetadata[0]  (88 bytes)
+0x0098:  InterfaceMetadata[1]  (88 bytes)
          ...
          (padded to 64-byte boundary)
+0xNNNN:  Interface 0 Data Region
          ┌─────────────┐
          │ Record 0    │  RecordHeader (16 bytes) + UserStruct
          ├─────────────┤
          │ Record 1    │
          ├─────────────┤
          │ ...         │
          ├─────────────┤
          │ Record N-1  │
          └─────────────┘
          (padded to 64-byte boundary)
+0xMMMM:  Interface 1 Data Region
          ...
```

### Alignment

- All data regions are 64-byte aligned to prevent false sharing between interfaces.
- Record headers are 8-byte aligned.
- Slot sizes are 8-byte aligned.

## Record Format

Each slot in the circular buffer consists of:

```
Offset  Size  Field
──────────────────────────────
  0      8    tx_timestamp_ns   (CLOCK_MONOTONIC, set by sender)
  8      4    sync              (0=empty, 1=writing, 2=ready)
 12      1    record_counter    (auto-incremented 0-255)
 13      3    padding
──────────────────────────────
 16      N    User struct data
```

Total: 16 bytes of overhead + user struct per record.

## Synchronization

### Per-Slot State Machine

Each record slot transitions through three states:

```
  (initial) ──→ empty (0) ──→ writing (1) ──→ ready (2) ──→ empty (0) ──→ ...
```

1. **Empty (0)**: Slot is available for writing. The sender waits here until the slot is empty, then atomically transitions to **writing** (1) using a CAS operation.

2. **Writing (1)**: Sender owns the slot exclusively. It writes the user data, sets the timestamp, increments the counter, then transitions to **ready** (2).

3. **Ready (2)**: Data is available for the receiver. The receiver polls the slot until it sees **ready**, reads the data, validates the counter, then transitions back to **empty** (0).

### Memory Ordering

- State transitions use `__atomic` builtins with appropriate memory ordering:
  - `MarkReady` uses `__ATOMIC_RELEASE` to ensure data writes are visible before the ready flag.
  - `IsReady` uses `__ATOMIC_ACQUIRE` to pair with `MarkReady`.
  - Initial empty-to-writing transition uses CAS with `__ATOMIC_SEQ_CST` for correctness.

### Sender Backpressure

If all slots are in the **ready** state (receiver is too slow), the sender spins in `WaitUntilEmptyAndLock` until a slot becomes empty. The spin count is bounded; after `max_spins` attempts, the write returns `Error::Busy`.

### Receiver Polling

The receiver polls the current read slot by checking the **ready** flag. Once ready, it reads the data, validates the record counter is consecutive, then marks the slot **empty** and advances its read index.

## Circular Buffer Behavior

### Writing

1. Sender reads `write_index` (local counter, not shared).
2. Waits for slot to be empty, then marks it **writing**.
3. Copies user data into the slot.
4. Sets `tx_timestamp_ns` and increments `record_counter`.
5. Marks slot **ready**.
6. Advances `write_index` modulo `max_records`.

### Reading

1. Receiver reads `read_index` (local counter, not shared).
2. Polls slot until **ready**.
3. Reads data and validates `record_counter` is consecutive.
4. Marks slot **empty**.
5. Advances `read_index` modulo `max_records`.

### Counter Validation

The 8-bit record counter is incremented by the sender for each write. The receiver expects `(last_read_counter + 1) & 0xFF`. A mismatch indicates data loss (records overwritten before being read). Counter wrap-around (255 → 0) is handled correctly by the modulo arithmetic.

## Code Generation Pipeline

```
config.json
    │
    ▼
validate.py    ← validates JSON schema and field types
    │
    ▼
lpipe_gen.py   ← generates C++ headers from template
    │
    ▼
interface.hpp.in
    │
    ├── lpipe_gen_vehicle_state.hpp
    ├── lpipe_gen_diagnostics.hpp
    ├── lpipe_gen_all.hpp
    └── lpipe_gen_layout.hpp
    │
    ▼
Compiled into application with lpipe_core library
```

## Assumptions and Limitations

1. **One sender, one receiver** per interface. The library does not support multiple concurrent senders or receivers.

2. **8-bit counter** cannot detect a full 256-record lap. If the receiver is more than 256 records behind, the counter will wrap around and appear valid. This is acceptable for the target use case (high-frequency, low-latency data streams where the receiver keeps up).

3. **Same machine, same endianness.** Both processes must run on the same host with the same architecture (both little-endian or both big-endian).

4. **Flat structs only.** Nested structures, pointers, or variable-length data are not supported.

5. **POSIX shared memory** persists until `shm_unlink` or system reboot. The library provides `SharedMemory::Unlink` for cleanup.
