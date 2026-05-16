# Architecture Findings — 2026-05-16 Review

## Critical

### C1. Owner-reading-own-data creates SPSC protocol violation (§5.6)
**Section**: §5.6 "Owner Can Also Read"
**Issue**: The architecture states the Owner can also read its own data for diagnostics, and that "both advance the same `read_index`." However, in an SPSC (Single-Producer/Single-Consumer) ring buffer, the Owner is already the single producer. If the Owner also reads, and a separate Reader also reads, both consumers advance the same `read_index`, causing data loss — one Reader's consumption races with the other's. The protocol is SPSC, not SPMC. Having two consumers on one `read_index` violates the invariant that exactly one thread updates `read_index`.
**Recommendation**: Either (a) explicitly prohibit Owner from calling `read()` and remove this feature, or (b) redesign to support an MPMC read pattern (e.g., per-reader read indices), or (c) clarify that Owner-read is only for diagnostic/verification under controlled conditions where no other Reader exists for that interface. The current wording implies this is safe for concurrent use, which it is not.

### C2. Config-level fcntl lock byte range overlaps with InterfaceDesc array (§5.2)
**Section**: §5.2, line 192
**Issue**: The Owner acquires a `fcntl(F_SETLK, F_WRLCK)` on byte range `[0, sizeof(ShmHeader))` = `[0, 64)`. However, POSIX record locking on Linux (`fcntl`) applies to *regular files*, not to `tmpfs`/`shm_open` file descriptors. On Linux, `/dev/shm/` files are on `tmpfs`, which may silently ignore `fcntl` locks. This makes the duplicate-Owner-detection mechanism unreliable on many Linux systems.
**Recommendation**: Document this limitation explicitly. Consider alternative Owner-exclusivity mechanisms (e.g., writing `owner_pid` to `ShmHeader` and checking process liveness via `/proc/<pid>`), or make `fcntl` locking optional with `LPIPE_NO_FCNTL_LOCK` always the default on `tmpfs`.

### C3. `InterfaceMeta._padding` field sizing inconsistency (§6.1 vs §3 layout)
**Section**: §6.1 line 280 vs §3 layout line 148
**Issue**: Section 3's layout diagram shows `InterfaceMeta` with `_reserved[48]` (renamed from `_padding`), while Section 6.1's code shows `_padding[48]`. But the diagram (line 148) says `_reserved[48]` while the code (line 280) says `_padding[48]`. More critically, the layout diagram says the field was "`sender_pid + next_counter + padding`" (removing two fields of 4+1=5 bytes and enlarging padding from 43 to 48), but the code struct declares `uint8_t _padding[48]`. The total would be: `4 (write_index) + 4 (read_index) + 8 (session_id) + 48 (_padding) = 64`. This is correct for `_padding[48]`. However, using `_reserved[48]` in the diagram vs `_padding[48]` in code must be reconciled — one should be chosen and used consistently. The current `common.hpp` uses `_padding[43]` with the old layout, so this new layout hasn't been implemented yet.

## Major

### M1. Write protocol step 6 — counter wraps from 255→0, not 256→1 (§5.4)
**Section**: §5.4, step 6
**Issue**: `next_counter = (next_counter + 1) & 0xFF` means counters cycle 1, 2, ..., 255, 0, 1, 2, ... The wrapping to 0 creates an ambiguity: after 255 writes, the counter reaches 0, which is the same as the initial reset value of `expected_counter` in a new session. If a Reader has consumed 255 records, the next record's counter will be 0, and the Reader's expected_counter calculation `(expected_counter + 1) & 0xFF` when `expected_counter=255` yields 0 — this works. But if the Owner crashes and restarts after exactly 255 writes (counter at 255), the new session starts at counter 1. The gap from 255→1 could be detected as CounterMismatch, which is correct. However, this edge case should be documented or tested.
**Severity**: Major — needs explicit documentation and a test case for the 255→0 wrap.

### M2. `initialized` atomic ordering concern (§4, ShmHeader)
**Section**: §4, ShmHeader layout line 115
**Issue**: `ShmHeader.initialized` is `std::atomic<uint32_t>`, but it's embedded in a `struct alignas(64)` alongside non-atomic fields (`magic`, `version`, `interface_count`, `total_size`, `owner_pid`). The current code uses `memory_order_release` for the initial store and `memory_order_acquire` for the load. However, `std::atomic<uint32_t>` may have different alignment requirements than plain `uint32_t` on some platforms, potentially causing the `static_assert(sizeof(ShmHeader) == 64)` to fail. On x86-64 this works, but it's not portable. Additionally, there's a subtlety: the release store on `initialized` only orders writes *before* it — but `owner_pid` (a non-atomic field) written before `initialized.store(1, release)` is not guaranteed to be visible to a Reader loading `initialized` with acquire, because `owner_pid` is not an atomic field. The Reader could see `initialized==1` but a stale `owner_pid`.
**Recommendation**: Either make `owner_pid` atomic as well, or write `owner_pid` before an `atomic_thread_fence(memory_order_release)` before writing `initialized`, and on the Reader side, load `initialized` with acquire and then use an `atomic_thread_fence(memory_order_acquire)` before reading `owner_pid`. Document this ordering requirement.

### M3. Missing `ALIGNAS` or alignment padding for `InterfaceDesc` array (§4)
**Section**: §4, layout diagram lines 120-131
**Issue**: The layout shows `InterfaceDesc[0]` right after `ShmHeader` (at offset 64). The `InterfaceDesc` is 128 bytes with `alignas` not specified. The C++ code has `static_assert(sizeof(InterfaceDesc) == 128)` but no `alignas` directive. If `InterfaceDesc` has alignment less than its size (it contains `uint64_t` fields requiring 8-byte alignment), and if the total header + descriptor area doesn't align the data region to 64 bytes, the C++ code in `compute_offsets` handles this by rounding up (`(offset + 63) & ~63`). However, the diagram shows "(padding to page boundary if needed)" between descriptors and data, while the code actually only pads to 64-byte boundaries, not page boundaries. This is inconsistent.
**Recommendation**: Correct the diagram to say "padding to 64-byte boundary" rather than "page boundary". A 4096-byte page boundary is much larger than necessary and would waste space.

### M4. `InterfaceConfig` struct is a trivial wrapper (§6.1, line 286-288)
**Section**: §6.1, `InterfaceConfig` definition
**Issue**: The architecture proposes that `InterfaceConfig` becomes just `{ InterfaceDef def; }` with no `Role` member. This means `InterfaceConfig` is identical to having `InterfaceDef` directly. The iteration plan adds a `Role` parameter to the `Endpoint` constructor separately. Having a struct with a single member of the same type is redundant indirection — you could just pass `InterfaceDef` directly. The current code uses `InterfaceConfig { InterfaceDef def; Role role; }`, and the v1 → v2 change removes `Role`. At that point, `InterfaceConfig` and `InterfaceDef` become synonymous.
**Recommendation**: Either (a) remove `InterfaceConfig` entirely and use `InterfaceDef` in the `Endpoint` constructor, or (b) keep it but document the explicit rationale (future extensibility, e.g., adding per-interface buffering config). The architecture doc mentions "InterfaceConfig simplified" but doesn't explain why the wrapper is kept.

### M5. Head-of-line blocking in SPSC with per-interface buffers
**Section**: §5.5, read protocol
**Issue**: Each interface has an independent SPSC ring buffer, so a slow Reader on one interface doesn't block others. However, the architecture doesn't address what happens when a Reader falls behind and the ring buffer wraps — the Owner overwrites unread records. The `write_index` advances past `read_index + max_records`, causing the linear distance to exceed `max_records`. The read protocol (§5.5 step 2) only returns `BufferEmpty` when `write_index == read_index`. It doesn't detect wrap-around data loss. If `write_index - read_index > max_records`, the reader has missed records. However, the counter mechanism (step 5-6) partially addresses this by detecting counter discontinuities — a missed record would cause a `CounterMismatch`, which unblocks the reader.
**Recommendation**: Document that wrapped buffers result in `CounterMismatch` for the reader, and that the reader should handle `CounterMismatch` by re-syncing (resetting `expected_counter` and re-polling) rather than treating it as a fatal error. This is implied by the crash-recovery logic but not explicitly stated for the buffer-full wrap scenario.

### M6. ShmRegion doesn't store shm name in v1 code (contradicts architecture)
**Section**: Architecture §3, "ShmRegion (RAII posix shm) | Stores name_ for shm_unlink"
**Issue**: Looking at the current `shm.hpp`, line 54 has `char name_[256]` and the destructor calls `shm_unlink`. However, the architecture states "Stores name_ for shm_unlink" as a key responsibility. The current implementation correctly stores the name. However, the architecture §5.3 says "Owner uses ShmRegion::Mode::CreateOrOpen" and §2 Use Case 9 says processes "optionally, if Owner) unlinks." The `ShmRegion` destructor always calls `shm_unlink` if `should_unlink_` is true (which is set for `CreateOrOpen` fresh creates and `Recreate`). This is correct behavior. No major issue here, but note that the Owner unlinking on destruction may race with a Reader still attached — the Reader's mmap remains valid until it unmaps, but the name is removed from `/dev/shm`, so a new Reader attempting to open the same segment will fail.

## Minor

### m1. Type mapping table missing `int32` signedness note (§8.3)
**Section**: §8.3
**Issue**: The table shows `int32` → `int32_t` but doesn't clarify that `int32_t` is a signed 32-bit integer. This is obvious to C++ developers, but a note that `float32` is IEEE 754 single-precision would improve clarity.

### m2. `uint8` record_counter wrapping should be documented (§5.4 step 6)
**Section**: §5.4
**Issue**: The masking `& 0xFF` means counters wrap at 256. This is mentioned briefly in the RecordHeader section ("0–255, auto-incremented by Owner"), but the implications for long-running sessions (>256 writes per interface) should be explicitly noted: after 256 writes, `record_counter` wraps to 0, which is fine for mismatch detection since the Reader compares `(expected_counter + 1) & 0xFF` to the record's counter.

### m3. Grammar: "best-effort" comment on removed `next_counter` (§5.2 / §6.1)
**Section**: §5.2, line 160; §6.1, line 280
**Issue**: The comment in §6.1 line 280 says `// was: sender_pid + next_counter + _padding[43]` but the correct original was `sender_pid + next_counter(_padding[43])`. The architecture §3 line 148 says `_reserved[48] (was: sender_pid + next_counter + padding)` which gives `4+1+43=48`, correct. The v1 code shows `_padding[43]` with `sender_pid` (4 bytes) and `next_counter` (1 byte) = 4+1+43 = 48 total padding bytes. But 4+1+8(session_id)+4(sender_pid)+1(next_counter)+43(padding) = 61, not 64. Wait: `InterfaceMeta` = `write_index(4) + read_index(4) + session_id(8) + sender_pid(4) + next_counter(1) + _padding[43]` = 4+4+8+4+1+43 = 64. Yes that's correct. In v2, it becomes `write_index(4) + read_index(4) + session_id(8) + _padding[48]` = 64. The math checks out, but the comment in §6.1 should more clearly show the field sizes to avoid confusion.

### m4. JSON schema — `"name"` maximum length vs C identifier rules (§8.2)
**Section**: §8.2
**Issue**: The rule says "valid C identifier" for the `name` field, and limits to 1-63 chars. However, C identifiers starting with an underscore followed by another underscore or uppercase letter (e.g., `__Name`) are reserved in C. The `is_valid_c_identifier` function in `schema.py` allows leading underscores. If the config `name` starts with `__`, the generated namespace `lpipe_gen___Name` is likely fine as C++, but C reserved identifiers should be flagged as a warning. The current `schema.py` allows this.

### m5. `ShmHeader.initialized` field position (§4 layout)
**Section**: §4, line 115
**Issue**: The comment says "0=creating, 1=ready" but there's no enum or named constant for these values. The code uses `0` and `1` as magic numbers in `endpoint.cpp` (line 87, 131, etc.). A named constant (e.g., `kInitializedReady = 1`) would improve readability.

### m6. Total SHM size calculation differs between architecture and Python (§8.2, §3)
**Section**: §8.2 rule about total SHM ≤ 1 GiB
**Issue**: The Python `_check_total_shm_size` includes a `page_size = 4096` padding, while the C++ `compute_offsets` uses `(offset + 63) & ~63` (64-byte alignment). The Python validator uses a conservative page-aligned estimate for validation while the actual layout is 64-byte aligned. This means a config could pass Python validation (under 1 GiB with 4KB padding estimate) but actually exceed 1 GiB with the real layout, or vice versa. However, since 4KB is more conservative than 64B, the Python check is stricter. Still, the inconsistency should be documented.