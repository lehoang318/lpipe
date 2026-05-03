# API Reference

## `lpipe::SharedMemory`

Low-level POSIX shared memory management. Provides create, open, unlink, and automatic cleanup on destruction.

### `Create`

```cpp
static std::optional<SharedMemory> Create(const char* name, size_t size);
```

Creates a new POSIX shared memory segment with the given `name` and `size`. Returns `std::nullopt` if the segment already exists (use `Unlink` first) or on system error.

### `Open`

```cpp
static std::optional<SharedMemory> Open(const char* name);
```

Opens an existing shared memory segment. Uses a two-step mmap process: maps one page to read the `GlobalHeader.total_size` field, then unmaps and re-maps with the full size. Returns `std::nullopt` if the segment does not exist or the header is invalid.

### `Unlink`

```cpp
static bool Unlink(const char* name);
```

Removes the shared memory segment. Returns `true` on success. Safe to call even if the segment does not exist (returns `false`).

### `data`

```cpp
void* data() const;
```

Returns a pointer to the mapped memory.

### `size`

```cpp
size_t size() const;
```

Returns the size of the mapped memory in bytes.

---

## `lpipe::ShmManager`

Manages the shared memory layout: global header, interface metadata array, and data regions.

### `Initialize`

```cpp
bool Initialize(const char* name, const InterfaceDef* defs, size_t num_defs);
```

Creates a shared memory segment and initializes the full layout:
1. Computes offsets for metadata and data regions using `CalculateLayout`.
2. Creates the shared memory segment with `SharedMemory::Create`.
3. Writes `GlobalHeader` with magic, version, and layout offsets.
4. Writes `InterfaceMetadata` entries for each interface.
5. Zero-initializes all record headers (sync states, counters, timestamps).

Returns `false` if the segment already exists or a system error occurs.

### `Attach`

```cpp
bool Attach(const char* name);
```

Opens an existing shared memory segment and validates the header (magic + version). Returns `false` if the segment does not exist or the header is invalid.

### `GetGlobalHeader`

```cpp
GlobalHeader* GetGlobalHeader() const;
```

Returns a pointer to the `GlobalHeader` at the start of the mapped memory, or `nullptr` if not attached.

### `GetMetadataArray`

```cpp
InterfaceMetadata* GetMetadataArray() const;
```

Returns a pointer to the interface metadata array, or `nullptr` if not attached.

### `FindInterface`

```cpp
InterfaceMetadata* FindInterface(const char* name) const;
```

Searches the metadata array for an interface by name. Returns a pointer to the matching `InterfaceMetadata`, or `nullptr` if not found.

---

## `lpipe::CircularBuffer`

Lock-free circular buffer for sending/receiving records over shared memory.

### `Init`

```cpp
bool Init(void* base_data, uint32_t max_records, uint32_t record_size, uint32_t user_offset);
```

Initializes the buffer. `base_data` points to the first record slot in shared memory. `user_offset` is typically `sizeof(RecordHeader)` (16). Returns `false` on invalid arguments.

### `Write`

```cpp
Error Write(const void* user_data);
```

Writes a record to the buffer. Waits (with bounded spinning) for an empty slot. Auto-increments the record counter and sets the timestamp. Returns `Error::Ok` on success, `Error::Busy` if the buffer is full.

### `Read`

```cpp
Error Read(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp);
```

Reads the next available record. Polls (with bounded spinning) until data is ready. Validates the record counter for consecutive ordering. Returns `Error::Ok` on success, `Error::Busy` if no data available (timeout), `Error::Corrupted` on counter mismatch.

### `TryWrite`

```cpp
Error TryWrite(const void* user_data);
```

Non-blocking write. Returns `Error::Busy` immediately if no empty slot is available.

### `TryRead`

```cpp
Error TryRead(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp);
```

Non-blocking read. Returns `Error::Busy` if no data is ready. If a counter mismatch is detected, the slot is marked empty and the read index is advanced (buffer remains operational), and `Error::Corrupted` is returned.

### `Skip`

```cpp
Error Skip();
```

Marks the current read slot as empty, advances the read index, and updates the expected counter. Used for error recovery.

### `max_records` / `record_size`

```cpp
uint32_t max_records() const;
uint32_t record_size() const;
```

Returns the buffer configuration parameters.

---

## `lpipe::TypedCircularBuffer<T>`

Type-safe wrapper around `CircularBuffer`.

### `Init`

```cpp
bool Init(const InterfaceMetadata* meta, void* shm_base);
```

Initializes from `InterfaceMetadata` and shared memory base pointer. Extracts `data_offset`, `max_records`, `record_size`, and `user_struct_offset_in_record` from metadata.

### `Write`

```cpp
Error Write(const T& data);
```

Writes a typed record.

### `Read`

```cpp
Error Read(T& data, uint8_t* out_counter = nullptr, uint64_t* out_timestamp = nullptr);
```

Reads a typed record. Optionally returns the counter and timestamp.

### `TryWrite` / `TryRead`

```cpp
Error TryWrite(const T& data);
Error TryRead(T& data, uint8_t* out_counter = nullptr, uint64_t* out_timestamp = nullptr);
```

Non-blocking variants.

---

## `lpipe::LpipeContext`

Convenience wrapper for sender and receiver setup.

### `InitializeSender`

```cpp
bool InitializeSender(const char* shm_name, const InterfaceDef* defs, size_t num_defs);
```

Creates and initializes shared memory as a sender. Calls `ShmManager::Initialize`.

### `InitializeReceiver`

```cpp
bool InitializeReceiver(const char* shm_name);
```

Attaches to existing shared memory as a receiver. Calls `ShmManager::Attach`.

### `FindInterface`

```cpp
const InterfaceMetadata* FindInterface(const char* name) const;
```

Finds an interface by name.

### `OpenTypedBuffer`

```cpp
template <typename T>
TypedCircularBuffer<T> OpenTypedBuffer(const char* name);
```

Returns a `TypedCircularBuffer<T>` for the named interface. Returns an invalid buffer (evaluates to `false`) if the interface is not found.

---

## Error Codes

| Value | Enum | Meaning |
|-------|------|---------|
| 0 | `Error::Ok` | Operation succeeded |
| 1 | `Error::InvalidArg` | Invalid argument |
| 2 | `Error::Exists` | Resource already exists |
| 3 | `Error::NotFound` | Resource not found |
| 4 | `Error::Busy` | Resource busy (timeout) |
| 5 | `Error::Overflow` | Buffer overflow |
| 6 | `Error::Corrupted` | Data corruption detected |

---

## Python Scripts

### `validate.py`

```bash
python3 scripts/validate.py <path>
```

Validates a JSON configuration file. Returns exit code 0 on success, prints errors to stderr on failure.

**Rules:**
- Must be valid JSON with a top-level `interfaces` array.
- Each interface must have `name` (string), `max_records` (int >= 1), and `fields` (array).
- Field names must be unique within an interface.
- Supported types: `uint8`, `uint32`, `int32`, `float32`, `bytes`.
- `bytes` fields must include `size` (int >= 1).
- Interface and field names must be valid C identifiers.

### `lpipe_gen.py`

```bash
python3 scripts/lpipe_gen.py -i <config.json> -o <output_dir>
```

Generates C++ headers from a JSON configuration. Produces:
- `lpipe_gen_<name>.hpp` per interface
- `lpipe_gen_all.hpp`
- `lpipe_gen_layout.hpp`
