# Iteration 3: Code Generation

**Parent plan:** [implementation-plan.md](./implementation-plan.md)
**Depends on:** Iteration 2 (JSON validation)

---

## Objective

Create the Python code generator that reads a validated JSON configuration and emits C++ headers. The generated headers must compile cleanly against the core library headers from Iteration 1. Generated code now includes `static_assert` size guards and pre-computed layout offset constants.

---

## Output Artifacts

| File | Description |
|------|-------------|
| `scripts/lpipe_gen.py` | Code generator entry point |
| `templates/interface_hpp.tmpl` | Template for per-interface generated header (includes `static_assert` size guard) |
| `templates/layout_hpp.tmpl` | Template for layout header (descriptor table + shm size + offset constants) |
| `templates/all_hpp.tmpl` | Template for umbrella include |
| `tests/test_generated.cpp` | Compilation test: includes generated headers, instantiates types, verifies `static_assert`s |
| `src/CMakeLists.txt` | Updated with `add_custom_target` for code generation |

---

## Detailed Implementation Steps

### Step 3.1: Create template files

1. `templates/interface_hpp.tmpl`:
   - Use `${...}` placeholders for `string.Template`: `${struct_name}`, `${include_guard}`, `${members}`, `${iface_name}`, `${max_records}`, `${record_align}`, `${python_size}`
   - Generate:
     ```cpp
     #pragma once
     #include <cstdint>
     #include <cstddef>
     #include <type_traits>
     #include "lpipe/common.hpp"
     #include "lpipe/circular_buffer.hpp"

     namespace lpipe_gen {

     struct ${struct_name} {
     ${members}
     };
     static_assert(std::is_standard_layout_v<${struct_name}>);
     static_assert(std::is_trivially_copyable_v<${struct_name}>);
     // Guard against Python/C++ size mismatch (addresses review F#10)
     static_assert(sizeof(${struct_name}) == ${python_size},
         "sizeof(${struct_name}) mismatch between Python generator and C++ compiler. "
         "Rebuild generated headers.");

     constexpr lpipe::InterfaceDef kInterfaceDef_${iface_name} = {
         "${iface_name}",
         ${max_records},
         sizeof(lpipe::RecordHeader) + sizeof(${struct_name}),
         alignof(${struct_name})
     };

     using ${iface_name}_Buffer = lpipe::TypedCircularBuffer<${struct_name}>;

     } // namespace lpipe_gen
     ```
   - Member generation loop: for each attribute:
     - `uint8` → `uint8_t ${name};`
     - `uint32` → `uint32_t ${name};`
     - `int32` → `int32_t ${name};`
     - `float32` → `float ${name};`
     - `bytes` → `uint8_t ${name}[${size}];`

2. `templates/layout_hpp.tmpl`:
   - Generate:
     ```cpp
     #pragma once
     ${interface_includes}
     #include "lpipe/common.hpp"

     namespace lpipe_gen {

     constexpr uint32_t kInterfaceCount = ${iface_count};

     constexpr lpipe::InterfaceDef kAllInterfaceDefs[${iface_count}] = {
         ${def_list}
     };

     constexpr uint64_t kTotalShmSize = ${total_size};

     // Per-interface offset constants (pre-computed by Python generator)
     // These eliminate the need for C++ recomputation (addresses review F#19)
     ${offset_constants}

     } // namespace lpipe_gen
     ```
   - `${offset_constants}` generates entries like:
     ```cpp
     constexpr uint64_t kOffset_vehicle_state_buffer = 448;
     constexpr uint64_t kOffset_vehicle_state_meta   = 5568;
     ```

3. `templates/all_hpp.tmpl`:
   - Generate:
     ```cpp
     #pragma once
     ${include_list}
     ```

### Step 3.2: Implement `scripts/lpipe_gen.py`

1. Import `schema` module from the same directory; import `string`, `sys`, `os`, `math`, `pathlib`
2. Define type mapping dictionary:
   ```python
   CPP_TYPE_MAP = {
       "uint8": "uint8_t", "uint32": "uint32_t",
       "int32": "int32_t", "float32": "float",
       "bytes": "uint8_t",
   }
   SIZEOF_MAP = {
       "uint8": 1, "uint32": 4, "int32": 4,
       "float32": 4, "bytes": None,
   }
   ```
3. Implement `generate_member_declaration(attr: Attribute) -> str`:
   - If `attr.type == "bytes"`: `f"uint8_t {attr.name}[{attr.size}];"`
   - Else: `f"{CPP_TYPE_MAP[attr.type]} {attr.name};"`
4. Implement `compute_struct_layout(attrs) -> (int, int)`:
   - Start with `offset = 0`, `max_align = 1`
   - For each attribute: compute alignment, align offset, advance offset, update max_align
   - Total size = `align_up(offset, max_align)`
   - Return `(total_size, max_align)`
5. Implement `generate_interface_header(iface: Interface, output_dir: str)`:
   - Load template from `templates/interface_hpp.tmpl`
   - Compute struct layout via `compute_struct_layout`
   - Build members string and substitute into template (including `${python_size}`)
   - Write to `{output_dir}/lpipe_gen_{iface.name}.hpp`
 6. Implement `compute_layout_offsets(config: Config) -> dict`:
    - Compute the byte offset of each interface's buffer_base and meta within the shm region using the same layout algorithm as the shared-memory initialization code (used by the `Endpoint` class in Iteration 4).
   - Return a dict: `{iface_name: {"buffer_offset": N, "meta_offset": M}, ...}`
7. Implement `compute_total_shm_size(config: Config) -> int`:
   - `size = sizeof(ShmHeader)` = 64
   - `size += len(config.interfaces) * sizeof(InterfaceDesc)` = count * 128
   - For each interface:
     - `buffer_bytes = record_size * max_records`
     - `buffer_bytes = align_up(buffer_bytes, 64)`
     - `size += buffer_bytes`
     - `size += sizeof(InterfaceMeta)` = 64
   - Return total; assert it fits in `uint64_t` and ≤ 1 GiB
8. Implement `generate_layout_header(config: Config, output_dir: str)`:
   - Build include list, def list, offset constants from `compute_layout_offsets`
   - Substitute into layout template
   - Write to `{output_dir}/lpipe_gen_layout.hpp`
9. Implement `generate_all_header(config: Config, output_dir: str)`:
   - Build include list (one `#include` per interface header + layout header)
   - Write to `{output_dir}/lpipe_gen_all.hpp`
10. Main entry point:
    - Args: `<config.json> <output_dir>`
    - Call `schema.validate_config(config_path)` to get `Config`
    - Create output directory if needed
    - Call each generate function
    - Print summary: "Generated N interface headers + layout + all"

### Step 3.3: Integrate code generation into CMake

1. In top-level `CMakeLists.txt`, add:
   ```cmake
   add_custom_target(generate_lpipe ALL
       COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/generated
       COMMAND python3 ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
               ${CMAKE_SOURCE_DIR}/config/example_interfaces.json
               ${CMAKE_BINARY_DIR}/generated
       COMMENT "Generating lpipe interface headers..."
       DEPENDS
           ${CMAKE_SOURCE_DIR}/config/example_interfaces.json
           ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
           ${CMAKE_SOURCE_DIR}/scripts/schema.py
           ${CMAKE_SOURCE_DIR}/templates/interface_hpp.tmpl
           ${CMAKE_SOURCE_DIR}/templates/layout_hpp.tmpl
           ${CMAKE_SOURCE_DIR}/templates/all_hpp.tmpl
   )
   ```
2. Make tests depend on generate_lpipe:
   ```cmake
   add_dependencies(lpipe_core generate_lpipe)
   target_include_directories(lpipe_core PUBLIC ${CMAKE_BINARY_DIR}/generated)
   ```

### Step 3.4: Write compilation test (`tests/test_generated.cpp`)

1. Include `lpipe_gen_all.hpp`
2. Create instances of each generated struct
3. Verify `static_assert`s from generated headers compile (trivially copyable, standard layout, size guard)
4. Verify `kInterfaceDef_*` constants have correct values
5. Verify `kTotalShmSize` is positive and reasonable
6. Verify that offset constants are consistent: buffer_offset < meta_offset < kTotalShmSize
7. Add test to `tests/CMakeLists.txt`

---

## Test Strategy

- Run `python3 scripts/lpipe_gen.py config/example_interfaces.json /tmp/test_gen/`
- Inspect generated files manually for correctness (size guards present, offset constants present)
- Build the full CMake project and verify `test_generated` compiles and passes
- **Introduce a deliberate size mismatch**: modify the Python generator to report wrong size, verify `static_assert` fails at compile time (manual check)
- Test validation + generation pipeline end-to-end

---

## Acceptance Criteria

- [ ] `python3 scripts/lpipe_gen.py config/example_interfaces.json <out_dir>` produces expected files
- [ ] Generated headers compile without warnings
- [ ] `static_assert` size guards present in each per-interface header with `${python_size}`
- [ ] `static_assert` checks in generated code verify layout correctness
- [ ] Layout offset constants emitted and consistent with `kTotalShmSize`
- [ ] `kTotalShmSize` computed by Python matches the size used by C++ code
- [ ] Template placeholders are fully substituted (no leftover `${` in output)
- [ ] Invalid JSON causes `schema.py` to reject before generation starts
