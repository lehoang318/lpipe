# Iteration 1: Core Shared Memory, Circular Buffer, Sync Primitives, JSON Validation

## Objective
Implement the foundational runtime library: POSIX shared memory abstraction, shared memory layout calculation, atomic synchronization primitives, the circular buffer algorithm, and the JSON configuration validator. All components must be fully unit-tested with no external test dependencies.

## Deliverables (Files to Create)

```
include/lpipe/common.hpp
include/lpipe/shm.hpp
src/shm.cpp
include/lpipe/sync.hpp
src/sync.cpp
include/lpipe/circular_buffer.hpp
src/circular_buffer.cpp
scripts/validate.py
tests/test_common.hpp
tests/test_shm.cpp
tests/test_sync.cpp
tests/test_circular_buffer.cpp
tests/test_validate.py
CMakeLists.txt
```

## Detailed Tasks

### Task 1.1: Common Types (`include/lpipe/common.hpp`)

Create `include/lpipe/common.hpp` with the following exact definitions:

```cpp
#pragma once
#include <cstdint>
#include <cstddef>

namespace lpipe {

constexpr uint64_t kMagic = 0x4C50495045000001ULL;  // 'LPIPE' + version suffix
constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxInterfaceNameLen = 63;
constexpr uint32_t kCacheLineSize = 64;

enum class Error {
    Ok = 0,
    InvalidArg,
    Exists,
    NotFound,
    Busy,
    Overflow,
    Corrupted,
};

// 16-byte header prepended to every user record in shared memory
struct alignas(8) RecordHeader {
    uint64_t tx_timestamp_ns;    // offset 0  (8 bytes)  CLOCK_MONOTONIC
    uint32_t sync;               // offset 8  (4 bytes)  0=empty, 1=writing, 2=ready
    uint8_t  record_counter;     // offset 12 (1 byte)   auto-incremented 0-255
    uint8_t  padding[3];         // offset 13 (3 bytes)
};
static_assert(sizeof(RecordHeader) == 16, "RecordHeader size must be 16");

// Metadata for one interface, stored in the global header region
struct InterfaceMetadata {
    char     name[kMaxInterfaceNameLen + 1];
    uint32_t max_records;
    uint32_t record_size;        // total bytes per slot = sizeof(RecordHeader) + aligned_user_size
    uint64_t data_offset;        // offset from shm base to first record
    uint32_t user_struct_size;   // size of user-defined struct
    uint32_t user_struct_offset_in_record; // = sizeof(RecordHeader) = 16
};

// Header at the very start of the shared memory segment
struct alignas(8) GlobalHeader {
    uint64_t magic;
    uint32_t version;
    uint32_t num_interfaces;
    uint64_t total_size;
    uint64_t metadata_offset;
    uint64_t data_offset;
};
static_assert(sizeof(GlobalHeader) == 40, "GlobalHeader size must be 40");

// Runtime definition used to compute layout (also used by code generator)
struct InterfaceDef {
    const char* name;
    uint32_t    max_records;
    uint32_t    user_struct_size;
    uint32_t    user_struct_align;
};

// Utility: align up
inline uint64_t AlignUp(uint64_t value, uint64_t alignment) {
    uint64_t mask = alignment - 1;
    return (value + mask) & ~mask;
}

} // namespace lpipe
```

**Assumption:** `RecordHeader` and `GlobalHeader` use `alignas(8)` to ensure predictable layout on all target platforms.

### Task 1.2: Shared Memory Manager (`include/lpipe/shm.hpp`, `src/shm.cpp`)

**`include/lpipe/shm.hpp`:**

```cpp
#pragma once
#include <cstdint>
#include <cstddef>
#include <optional>
#include <vector>
#include "lpipe/common.hpp"

namespace lpipe {

class SharedMemory {
public:
    static std::optional<SharedMemory> Create(const char* name, size_t size);
    static std::optional<SharedMemory> Open(const char* name);
    ~SharedMemory();
    SharedMemory(SharedMemory&& other) noexcept;
    SharedMemory& operator=(SharedMemory&& other) noexcept;
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;
    void* data() const { return data_; }
    size_t size() const { return size_; }
    bool Unlink();
private:
    SharedMemory(int fd, void* data, size_t size, bool owner);
    int fd_;
    void* data_;
    size_t size_;
    bool owner_;
};

class ShmManager {
public:
    bool Initialize(const char* name, const InterfaceDef* defs, size_t num_defs);
    bool Attach(const char* name);
    void* Base() const { return shm_ ? shm_->data() : nullptr; }
    GlobalHeader* GetGlobalHeader() const;
    InterfaceMetadata* GetMetadataArray() const;
    InterfaceMetadata* FindInterface(const char* name) const;
    size_t TotalSize() const { return total_size_; }
private:
    std::optional<SharedMemory> shm_;
    size_t total_size_ = 0;
};

} // namespace lpipe
```

**`src/shm.cpp` implementation requirements:**

1. `SharedMemory::Create`:
   - Call `shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0666)`.
   - On success, `ftruncate(fd, size)`, then `mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)`.
   - Return `SharedMemory(fd, addr, size, /*owner=*/true)`.
   - If `shm_open` fails with `EEXIST`, return `std::nullopt`.

2. `SharedMemory::Open`:
   - Call `shm_open(name, O_RDWR, 0666)`.
   - **Two-step mmap approach:** First, `mmap` exactly one page (`sysconf(_SC_PAGESIZE)`) to read the `GlobalHeader` and determine `total_size`. Do NOT trust a size argument.
   - `munmap` the temporary mapping.
   - Second, `mmap(nullptr, total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)` with the full size from `GlobalHeader.total_size`.
   - Return `SharedMemory(fd, addr, total_size, /*owner=*/false)`.

3. `SharedMemory` destructor:
   - `munmap(data_, size_)`.
   - `close(fd_)`.

4. `SharedMemory::Unlink`:
   - Call `shm_unlink(name)` (store name in class or require caller to pass it). **Correction:** Since POSIX `shm_unlink` takes a name, and the fd doesn't retain the name, add a `const char* name_` member to `SharedMemory`, populated in Create/Open. Alternatively, make `Unlink` a static method `static bool Unlink(const char* name)`.
   - **Decision:** Make `Unlink` a static method: `static bool Unlink(const char* name);`. Update header accordingly.

5. `ShmManager::Initialize`:
   - Compute layout via a private helper `CalculateLayout`.
   - Layout algorithm (pseudocode):
     ```
     metadata_offset = sizeof(GlobalHeader) padded to kCacheLineSize
     data_offset = metadata_offset + num_defs * sizeof(InterfaceMetadata)
     data_offset = AlignUp(data_offset, kCacheLineSize)
     for each def in defs:
         aligned_user = AlignUp(def.user_struct_size, def.user_struct_align)
         aligned_user = max(aligned_user, 8) // at least 8 bytes for simplicity
         record_size = sizeof(RecordHeader) + aligned_user
         record_size = AlignUp(record_size, 8)
         interface_data_size = def.max_records * record_size
         interface_data_size = AlignUp(interface_data_size, kCacheLineSize)
         store metadata entry with data_offset
         data_offset += interface_data_size
     total_size = data_offset
     ```
   - Call `SharedMemory::Create(name, total_size)`.
   - Write `GlobalHeader` with magic, version, num_defs, total_size, metadata_offset, data_offset.
   - Write `InterfaceMetadata` array (name, max_records, record_size, data_offset, user_struct_size, user_struct_offset=16).
   - After writing metadata, zero-initialize all record headers in every interface data region. For each interface, iterate over its slots and set the `sync` field to 0. This handles reused shared memory segments that may contain stale data.

6. `ShmManager::Attach`:
   - Call `SharedMemory::Open(name)`.
   - Verify `GlobalHeader.magic == kMagic` and `version == kVersion`.
   - If invalid, return false.

7. `ShmManager::FindInterface`:
   - Linear scan over metadata array comparing `name`.
   - Return pointer to matching `InterfaceMetadata` or `nullptr`.

### Task 1.3: Synchronization Primitives (`include/lpipe/sync.hpp`, `src/sync.cpp`)

**`include/lpipe/sync.hpp`:**

```cpp
#pragma once
#include <cstdint>
#include <time.h>

namespace lpipe {
namespace sync {

// Spinlock on a uint32_t in shared memory (value 0 = unlocked, 1 = locked)
bool TryLock(uint32_t* lock);
void Lock(uint32_t* lock, uint32_t max_spins = 100000);
void Unlock(uint32_t* lock);

// Per-record state machine
bool IsReady(const uint32_t* sync);          // == 2
void MarkWriting(uint32_t* sync);            // store 1
void MarkReady(uint32_t* sync);              // store 2
void MarkEmpty(uint32_t* sync);              // store 0

// Wait until a record is empty, then atomically mark it as writing.
// Returns false if max_spins exceeded (backpressure / full buffer).
bool WaitUntilEmptyAndLock(uint32_t* sync, uint32_t max_spins = 100000);

inline uint64_t NowNs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

} // namespace sync
} // namespace lpipe
```

**`src/sync.cpp` implementation requirements:**
- Use GCC `__atomic` builtins for all operations.
- `TryLock`: `__atomic_compare_exchange_n(lock, &expected, 1, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)`.
- `Lock`: spin with `TryLock`; if `max_spins` reached, continue spinning indefinitely but yield via `sched_yield()` every 1000 iterations. *(Note: for tests, we may want bounded spinning; for production, unbounded is acceptable for IPC.)*
- **Correction:** For tests, bounded spinning is better. Implement `Lock` as bounded: after `max_spins`, return without acquiring. But the header says `void Lock`. Change to `bool Lock(uint32_t* lock, uint32_t max_spins = 100000);` returning true if acquired.
- `Unlock`: `__atomic_store_n(lock, 0, __ATOMIC_RELEASE)`.
- `IsReady`: `__atomic_load_n(sync, __ATOMIC_ACQUIRE) == 2`.
- `MarkWriting`: `__atomic_store_n(sync, 1, __ATOMIC_SEQ_CST)`.
- `MarkReady`: `__atomic_store_n(sync, 2, __ATOMIC_RELEASE)`.
- `MarkEmpty`: `__atomic_store_n(sync, 0, __ATOMIC_RELEASE)`.
- `WaitUntilEmptyAndLock`: spin reading `__atomic_load_n(sync, __ATOMIC_RELAXED)` until it is 0, then `TryLock`. If `max_spins` exceeded, return false.

**Updated header signature for `Lock`:**
```cpp
bool Lock(uint32_t* lock, uint32_t max_spins = 100000);
```

### Task 1.4: Circular Buffer (`include/lpipe/circular_buffer.hpp`, `src/circular_buffer.cpp`)

**`include/lpipe/circular_buffer.hpp`:**

```cpp
#pragma once
#include <cstdint>
#include <cstddef>
#include "lpipe/common.hpp"

namespace lpipe {

class CircularBuffer {
public:
    CircularBuffer() = default;
    CircularBuffer(const CircularBuffer&) = delete;
    CircularBuffer& operator=(const CircularBuffer&) = delete;
    CircularBuffer(CircularBuffer&&) = default;
    CircularBuffer& operator=(CircularBuffer&&) = default;
    // base_data: pointer to the first record of this interface in shm
    bool Init(void* base_data, uint32_t max_records, uint32_t record_size, uint32_t user_offset);
    Error Write(const void* user_data);
    Error Read(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp);
    Error TryWrite(const void* user_data);
    Error TryRead(void* user_data, uint8_t* out_counter, uint64_t* out_timestamp);
    Error Skip();  // mark current slot empty and advance read_index (error recovery)
    uint32_t max_records() const { return max_records_; }
    uint32_t record_size() const { return record_size_; }
private:
    uint8_t* data_ = nullptr;
    uint32_t max_records_ = 0;
    uint32_t record_size_ = 0;
    uint32_t user_offset_ = 0;
    uint32_t write_index_ = 0;        // local to sender instance
    uint8_t  last_written_counter_ = 255; // local to sender
    uint32_t read_index_ = 0;         // local to receiver instance
    uint8_t  last_read_counter_ = 255;    // local to receiver
};

} // namespace lpipe
```

**`src/circular_buffer.cpp` implementation requirements:**

1. `Init`:
   - Store arguments. Compute `user_offset_` (should be 16, but trust argument).

2. `TryWrite`:
   - Compute slot address: `data_ + write_index_ * record_size_`.
   - Cast first 16 bytes to `RecordHeader*`.
   - Call `sync::WaitUntilEmptyAndLock(&header->sync, max_spins=1)`.
   - If false, return `Error::Busy`.
   - `std::memcpy(data_ + user_offset_, user_data, record_size_ - user_offset_)`.
   - `header->tx_timestamp_ns = sync::NowNs()`.
   - `last_written_counter_ = (last_written_counter_ + 1) & 0xFF`.
   - `header->record_counter = last_written_counter_`.
   - `sync::MarkReady(&header->sync)`.
   - `write_index_ = (write_index_ + 1) % max_records_`.
   - Return `Error::Ok`.

3. `Write`:
   - Same as `TryWrite` but call `sync::WaitUntilEmptyAndLock` with default `max_spins=100000`.
   - If it returns false, return `Error::Busy`.

4. `TryRead`:
   - Compute slot address: `data_ + read_index_ * record_size_`.
   - Cast to `RecordHeader*`.
   - If `!sync::IsReady(&header->sync)`, return `Error::Busy`.
   - Read `counter = header->record_counter`.
   - Expected counter: `(last_read_counter_ + 1) & 0xFF`.
   - If `counter != expected`:
     - Mark the slot empty: `sync::MarkEmpty(&header->sync)`.
     - Advance `read_index_ = (read_index_ + 1) % max_records_`.
     - Return `Error::Corrupted`.
   - `std::memcpy(user_data, slot + user_offset_, record_size_ - user_offset_)`.
   - `*out_counter = counter; *out_timestamp = header->tx_timestamp_ns;`
   - `last_read_counter_ = counter;`
   - `sync::MarkEmpty(&header->sync)`.
   - `read_index_ = (read_index_ + 1) % max_records_`.
   - Return `Error::Ok`.

5. `Read`:
   - Spin on `TryRead` until it returns `Ok`, or until a local spin limit is reached.
   - For iteration 1, implement bounded spin (e.g., 100000 attempts), then return `Error::Busy`.

6. `Skip`:
   - Compute slot address: `data_ + read_index_ * record_size_`.
   - Cast to `RecordHeader*`.
   - `sync::MarkEmpty(&header->sync)`.
   - `read_index_ = (read_index_ + 1) % max_records_`.
   - Return `Error::Ok`.

**Important:** The `CircularBuffer` instance must NOT be stored in shared memory. `write_index_`, `read_index_`, and counter state are local to each process.

### Task 1.5: JSON Validator (`scripts/validate.py`)

Create `scripts/validate.py` with the following behavior:

**CLI:**
```bash
python3 scripts/validate.py <path_to_config.json>
```
- Prints nothing and exits 0 on success.
- Prints error messages to stderr and exits 1 on failure.

**API:**
```python
def validate_config(path: str) -> None:
    ...
```
- Raises `ValueError` with a descriptive message on any validation failure.
- Returns `None` on success.

**Validation rules:**
1. File must be valid JSON.
2. Root must be an object with key `"interfaces"` containing a non-empty array.
3. Each interface must be an object with:
   - `"name"`: non-empty string, length <= 63, valid C identifier (`^[a-zA-Z_][a-zA-Z0-9_]*$`).
   - `"max_records"`: integer, `1 <= max_records <= 1_000_000`.
   - `"fields"`: non-empty array.
4. Each field must be an object with:
   - `"name"`: non-empty string, valid C identifier, unique within the interface.
   - `"type"`: one of `"uint8"`, `"uint32"`, `"int32"`, `"float32"`, `"bytes"`.
   - If `"type" == "bytes"`, must have `"size"`: integer, `1 <= size <= 65535`.
5. No duplicate interface names across the entire file.
6. No unsupported keys at any level (fail on unknown keys to catch typos).

**Python stdlib only.** No `jsonschema`, no third-party packages.

### Task 1.6: Unit Tests

Create `tests/test_common.hpp`:

```cpp
#pragma once
#include <iostream>
#include <cstdlib>

#define TEST(name) void test_##name()
#define RUN_TEST(name) do { std::cout << "  test_" #name " ... "; test_##name(); std::cout << "PASS\n"; } while(0)
#define ASSERT_TRUE(x) do { if (!(x)) { std::cerr << "FAIL: " #x " at " << __FILE__ ":" << __LINE__ << "\n"; std::exit(1); } } while(0)
#define ASSERT_EQ(a,b) do { if ((a) != (b)) { std::cerr << "FAIL: " #a " (" << (a) << ") != " #b " (" << (b) << ") at " << __FILE__ ":" << __LINE__ << "\n"; std::exit(1); } } while(0)
#define ASSERT_NE(a,b) do { if ((a) == (b)) { std::cerr << "FAIL: " #a " == " #b " at " << __FILE__ ":" << __LINE__ << "\n"; std::exit(1); } } while(0)
```

**`tests/test_shm.cpp`:**

```cpp
#include "test_common.hpp"
#include "lpipe/shm.hpp"
#include <cstring>

using namespace lpipe;

TEST(create_open_unlink) {
    const char* name = "/lpipe_test_create";
    SharedMemory::Unlink(name); // cleanup from prior runs
    auto shm = SharedMemory::Create(name, 4096);
    ASSERT_TRUE(shm.has_value());
    ASSERT_EQ(shm->size(), 4096);
    ASSERT_NE(shm->data(), nullptr);
    std::memset(shm->data(), 0xAB, 4096);
    // Re-create should fail
    auto shm2 = SharedMemory::Create(name, 4096);
    ASSERT_TRUE(!shm2.has_value());
    // Open should succeed
    auto shm3 = SharedMemory::Open(name);
    ASSERT_TRUE(shm3.has_value());
    ASSERT_EQ(shm3->size(), 4096);
    ASSERT_EQ(static_cast<uint8_t*>(shm3->data())[0], 0xAB);
    ASSERT_TRUE(SharedMemory::Unlink(name));
    ASSERT_TRUE(!SharedMemory::Open(name).has_value());
}

TEST(manager_layout) {
    const char* name = "/lpipe_test_layout";
    SharedMemory::Unlink(name);
    InterfaceDef defs[] = {
        {"iface_a", 10, 24, 8},
        {"iface_b", 5,  8,  4},
    };
    ShmManager mgr;
    ASSERT_TRUE(mgr.Initialize(name, defs, 2));
    ASSERT_TRUE(mgr.TotalSize() > sizeof(GlobalHeader));
    auto* gh = mgr.GetGlobalHeader();
    ASSERT_EQ(gh->magic, kMagic);
    ASSERT_EQ(gh->version, kVersion);
    ASSERT_EQ(gh->num_interfaces, 2u);
    auto* meta = mgr.GetMetadataArray();
    ASSERT_TRUE(std::strcmp(meta[0].name, "iface_a") == 0);
    ASSERT_TRUE(std::strcmp(meta[1].name, "iface_b") == 0);
    ASSERT_EQ(meta[0].max_records, 10u);
    ASSERT_EQ(meta[1].max_records, 5u);
    ASSERT_EQ(meta[0].user_struct_offset_in_record, 16u);
    auto* found = mgr.FindInterface("iface_b");
    ASSERT_TRUE(found != nullptr);
    ASSERT_EQ(found->max_records, 5u);
    ASSERT_TRUE(SharedMemory::Unlink(name));
}

int main() {
    std::cout << "test_shm\n";
    RUN_TEST(create_open_unlink);
    RUN_TEST(manager_layout);
    std::cout << "All tests passed.\n";
    return 0;
}
```

**`tests/test_sync.cpp`:**

```cpp
#include "test_common.hpp"
#include "lpipe/sync.hpp"
#include <thread>
#include <atomic>

using namespace lpipe;

TEST(spinlock_basic) {
    alignas(4) uint32_t lock = 0;
    ASSERT_TRUE(sync::TryLock(&lock));
    ASSERT_TRUE(!sync::TryLock(&lock));
    sync::Unlock(&lock);
    ASSERT_TRUE(sync::TryLock(&lock));
    sync::Unlock(&lock);
}

TEST(spinlock_threaded) {
    alignas(4) uint32_t lock = 0;
    std::atomic<uint32_t> counter{0};
    auto worker = [&]() {
        for (int i = 0; i < 10000; ++i) {
            while (!sync::TryLock(&lock)) {}
            uint32_t c = counter.load(std::memory_order_relaxed);
            counter.store(c + 1, std::memory_order_relaxed);
            sync::Unlock(&lock);
        }
    };
    std::thread t1(worker);
    std::thread t2(worker);
    t1.join();
    t2.join();
    ASSERT_EQ(counter.load(), 20000u);
}

TEST(record_state_machine) {
    alignas(4) uint32_t state = 0;
    ASSERT_TRUE(!sync::IsReady(&state));
    sync::MarkWriting(&state);
    ASSERT_TRUE(!sync::IsReady(&state));
    sync::MarkReady(&state);
    ASSERT_TRUE(sync::IsReady(&state));
    sync::MarkEmpty(&state);
    ASSERT_TRUE(!sync::IsReady(&state));
}

int main() {
    std::cout << "test_sync\n";
    RUN_TEST(spinlock_basic);
    RUN_TEST(spinlock_threaded);
    RUN_TEST(record_state_machine);
    std::cout << "All tests passed.\n";
    return 0;
}
```

**`tests/test_circular_buffer.cpp`:**

```cpp
#include "test_common.hpp"
#include "lpipe/circular_buffer.hpp"
#include "lpipe/sync.hpp"
#include <cstring>
#include <vector>

using namespace lpipe;

TEST(write_read_single) {
    alignas(64) uint8_t memory[1024];
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer buf;
    ASSERT_TRUE(buf.Init(memory, 4, 32, 16));
    uint8_t payload[16];
    std::memset(payload, 0x11, sizeof(payload));
    ASSERT_EQ(buf.Write(payload), Error::Ok);
    uint8_t out[16];
    uint8_t counter = 0;
    uint64_t ts = 0;
    ASSERT_EQ(buf.Read(out, &counter, &ts), Error::Ok);
    ASSERT_TRUE(std::memcmp(out, payload, 16) == 0);
    ASSERT_EQ(counter, 0u);
    ASSERT_TRUE(ts > 0);
}

TEST(wrap_around_and_counter) {
    alignas(64) uint8_t memory[4096];
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer buf;
    ASSERT_TRUE(buf.Init(memory, 4, 32, 16));
    uint8_t payload[16];
    for (uint8_t i = 0; i < 10; ++i) {
        std::memset(payload, i, sizeof(payload));
        ASSERT_EQ(buf.Write(payload), Error::Ok);
    }
    uint8_t out[16];
    uint8_t counter = 0;
    uint64_t ts = 0;
    for (uint8_t i = 0; i < 10; ++i) {
        ASSERT_EQ(buf.Read(out, &counter, &ts), Error::Ok);
        ASSERT_EQ(out[0], i);
        ASSERT_EQ(counter, i % 256);
    }
}

TEST(backpressure_full_buffer) {
    alignas(64) uint8_t memory[1024];
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer sender;
    CircularBuffer receiver;
    ASSERT_TRUE(sender.Init(memory, 2, 32, 16));
    ASSERT_TRUE(receiver.Init(memory, 2, 32, 16));
    uint8_t payload[16] = {};
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(sender.TryWrite(payload), Error::Busy); // both slots ready, not empty
    uint8_t out[16];
    uint8_t counter;
    uint64_t ts;
    ASSERT_EQ(receiver.Read(out, &counter, &ts), Error::Ok);
    ASSERT_EQ(sender.TryWrite(payload), Error::Ok); // now one slot is empty
}

TEST(corruption_detection) {
    alignas(64) uint8_t memory[1024];
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer sender;
    CircularBuffer receiver;
    ASSERT_TRUE(sender.Init(memory, 4, 32, 16));
    ASSERT_TRUE(receiver.Init(memory, 4, 32, 16));
    uint8_t payload[16] = {};
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    // Corrupt the record counter in slot 0
    auto* header = reinterpret_cast<RecordHeader*>(memory);
    header->record_counter = 99; // expected 0
    sync::MarkReady(&header->sync);
    uint8_t out[16];
    uint8_t counter;
    uint64_t ts;
    ASSERT_EQ(receiver.Read(out, &counter, &ts), Error::Corrupted);
    // After corruption, the slot should have been marked empty, so the next
    // read on the remaining slots should work.
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(sender.Write(payload), Error::Ok);
    ASSERT_EQ(receiver.Read(out, &counter, &ts), Error::Ok);
    ASSERT_EQ(counter, 1u);
}

TEST(counter_wrap_around) {
    alignas(64) uint8_t memory[4096];
    std::memset(memory, 0, sizeof(memory));
    CircularBuffer buf;
    ASSERT_TRUE(buf.Init(memory, 4, 32, 16));
    uint8_t payload[16] = {};
    // Write 260 records (more than 256 to force wrap-around)
    for (int i = 0; i < 260; ++i) {
        ASSERT_EQ(buf.Write(payload), Error::Ok);
    }
    uint8_t out[16];
    uint8_t counter = 0;
    uint64_t ts = 0;
    uint8_t expected_counter = 0;
    for (int i = 0; i < 260; ++i) {
        ASSERT_EQ(buf.Read(out, &counter, &ts), Error::Ok);
        ASSERT_EQ(counter, expected_counter);
        expected_counter = (expected_counter + 1) & 0xFF;
    }
}

int main() {
    std::cout << "test_circular_buffer\n";
    RUN_TEST(write_read_single);
    RUN_TEST(wrap_around_and_counter);
    RUN_TEST(backpressure_full_buffer);
    RUN_TEST(corruption_detection);
    RUN_TEST(counter_wrap_around);
    std::cout << "All tests passed.\n";
    return 0;
}
```

**`tests/test_validate.py`:**

```python
#!/usr/bin/env python3
import unittest
import sys
import os
import json
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', 'scripts'))
import validate

class TestValidate(unittest.TestCase):
    def _write(self, data):
        fd, path = tempfile.mkstemp(suffix='.json')
        with os.fdopen(fd, 'w') as f:
            json.dump(data, f)
        return path

    def test_valid_minimal(self):
        cfg = {
            "interfaces": [
                {
                    "name": "foo",
                    "max_records": 10,
                    "fields": [
                        {"name": "x", "type": "uint32"}
                    ]
                }
            ]
        }
        path = self._write(cfg)
        self.assertIsNone(validate.validate_config(path))

    def test_empty_fields(self):
        cfg = {
            "interfaces": [
                {
                    "name": "foo",
                    "max_records": 10,
                    "fields": []
                }
            ]
        }
        path = self._write(cfg)
        with self.assertRaises(ValueError):
            validate.validate_config(path)

    def test_unsupported_type(self):
        cfg = {
            "interfaces": [
                {
                    "name": "foo",
                    "max_records": 10,
                    "fields": [
                        {"name": "x", "type": "double"}
                    ]
                }
            ]
        }
        path = self._write(cfg)
        with self.assertRaises(ValueError):
            validate.validate_config(path)

    def test_invalid_max_records_zero(self):
        cfg = {
            "interfaces": [
                {
                    "name": "foo",
                    "max_records": 0,
                    "fields": [
                        {"name": "x", "type": "uint8"}
                    ]
                }
            ]
        }
        path = self._write(cfg)
        with self.assertRaises(ValueError):
            validate.validate_config(path)

    def test_duplicate_interface_names(self):
        cfg = {
            "interfaces": [
                {
                    "name": "foo",
                    "max_records": 10,
                    "fields": [{"name": "x", "type": "uint32"}]
                },
                {
                    "name": "foo",
                    "max_records": 10,
                    "fields": [{"name": "y", "type": "uint32"}]
                }
            ]
        }
        path = self._write(cfg)
        with self.assertRaises(ValueError):
            validate.validate_config(path)

    def test_bytes_without_size(self):
        cfg = {
            "interfaces": [
                {
                    "name": "foo",
                    "max_records": 10,
                    "fields": [
                        {"name": "blob", "type": "bytes"}
                    ]
                }
            ]
        }
        path = self._write(cfg)
        with self.assertRaises(ValueError):
            validate.validate_config(path)

if __name__ == '__main__':
    unittest.main()
```

### Task 1.7: CMake Build (`CMakeLists.txt`)

Create `CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.25)
project(lpipe LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Core library
add_library(lpipe_core STATIC
    src/shm.cpp
    src/sync.cpp
    src/circular_buffer.cpp
)
target_include_directories(lpipe_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_options(lpipe_core PRIVATE -Wall -Wextra -Wpedantic)
# pthread needed for std::thread in tests; library itself does not require it
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# Tests
enable_testing()

add_executable(test_shm tests/test_shm.cpp)
target_link_libraries(test_shm PRIVATE lpipe_core)
add_test(NAME test_shm COMMAND test_shm)

add_executable(test_sync tests/test_sync.cpp)
target_link_libraries(test_sync PRIVATE lpipe_core Threads::Threads)
add_test(NAME test_sync COMMAND test_sync)

add_executable(test_circular_buffer tests/test_circular_buffer.cpp)
target_link_libraries(test_circular_buffer PRIVATE lpipe_core)
add_test(NAME test_circular_buffer COMMAND test_circular_buffer)

# Python validation tests
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
add_test(NAME test_validate COMMAND ${Python3_EXECUTABLE} tests/test_validate.py)
```

## Test Commands

```bash
mkdir -p build && cd build
cmake ..
make -j
cmake --build . --target test_shm test_sync test_circular_buffer
ctest --output-on-failure
```

## Success Criteria

1. `test_shm` passes: shared memory can be created, opened, read/written, unlinked, and duplicate creation is rejected.
2. `test_sync` passes: spinlock works in single-threaded and two-threaded scenarios; record state machine transitions correctly.
3. `test_circular_buffer` passes: write/read single record, wrap-around with correct counters, backpressure on full buffer, corruption detection when counter is tampered with.
4. `test_validate.py` passes: valid configs accepted; empty fields, unsupported types, invalid max_records, duplicate names, and missing bytes size are all rejected with exceptions.
5. `CMakeLists.txt` configures successfully with CMake 3.25+ and GCC.
6. No compiler warnings with `-Wall -Wextra -Wpedantic`.
7. No external C++ or Python dependencies are introduced.
