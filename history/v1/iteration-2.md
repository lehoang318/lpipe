# Iteration 2: JSON Schema & Validation

**Parent plan:** [implementation-plan.md](./implementation-plan.md)
**Depends on:** None (independent of Iteration 1)

---

## Objective

Create the Python validation tooling. The `schema.py` module parses a JSON configuration file and validates it against the structural rules defined in the architecture. Invalid inputs produce clear error messages and non-zero exit codes. Validation now enforces explicit upper bounds for `bytes` size and interface name length.

---

## Output Artifacts

| File | Description |
|------|-------------|
| `scripts/schema.py` | `Config`, `Interface`, `Attribute` data classes; `validate(json_path) -> Config` function |
| `scripts/test_validation.py` | Comprehensive validation tests (positive and negative cases) |
| `config/example_interfaces.json` | Valid example JSON for testing and demonstration |

---

## Detailed Implementation Steps

### Step 2.1: Create `config/example_interfaces.json`

1. Use the example from architecture §8.1 with 2 interfaces (`vehicle_state` and `diagnostics`)
2. Ensure it exercises all supported types: `float32`, `uint8`, `uint32`, `bytes`
3. Keep it small enough to be easily hand-edited

### Step 2.2: Implement `scripts/schema.py`

1. Use only Python standard library modules: `json`, `sys`, `dataclasses`, `typing`
2. Define data classes:
   ```python
   @dataclass
   class Attribute:
       name: str
       type: str
       size: int = 0

   @dataclass
   class Interface:
       name: str
       max_records: int
       attributes: list

   @dataclass
   class Config:
       version: str
       interfaces: list
   ```
3. Define constants:
   - `SUPPORTED_TYPES = {"uint8", "uint32", "int32", "float32", "bytes"}`
   - `FIXED_SIZE_TYPES = {"uint8", "uint32", "int32", "float32"}`
   - `MAX_INTERFACES = 64`
   - `MAX_RECORDS = 65536`
   - `MAX_BYTES_SIZE = 65536`       — upper bound for `bytes` attribute size
   - `MAX_INTERFACE_NAME_LEN = 63`  — leave room for null terminator in 64-char array
4. Implement `validate_config(json_path: str) -> Config`:
   - Open and parse the JSON file with `json.load()`
   - Run the validation rules in order (see architecture §8.2), including the new rules:
     - Interface name: `1 <= len(name) <= 63` and `name.isidentifier()`
     - `bytes` size: `isinstance(size, int) and 1 <= size <= MAX_BYTES_SIZE`
   - On any failure: `print(f"ERROR: {msg}", file=sys.stderr); sys.exit(1)`
   - If all checks pass, construct and return a `Config` dataclass instance
5. Implement helper functions (each returns `Optional[str]` error message):
   - `_check_top_level(data)`
   - `_check_version(data)`
   - `_check_interfaces_array(data)`
   - `_check_interface(iface_data, seen_names)` — includes name length check
   - `_check_attributes(attrs, iface_name)`
   - `_check_attribute(attr, iface_name, seen_attr_names)` — includes bytes size upper bound
6. Support running as `__main__`:
   ```python
   if __name__ == "__main__":
       if len(sys.argv) != 2:
           print("Usage: python schema.py <config.json>", file=sys.stderr)
           sys.exit(1)
       validate_config(sys.argv[1])
       print("Validation OK")
   ```

### Step 2.3: Implement `scripts/test_validation.py`

1. Use `unittest` (standard library)
2. Test cases:
   - **Positive**: valid config parses without errors
   - **Negative - empty interfaces**: `"interfaces": []` → error
   - **Negative - empty attributes**: interface with `"attributes": []` → error
   - **Negative - unsupported type**: attribute with `"type": "float64"` → error
   - **Negative - invalid max_records**: `"max_records": 0` or `-1` or `999999` → error
   - **Negative - bytes without size**: `{"name": "data", "type": "bytes"}` → error
   - **Negative - bytes with zero size**: `{"name": "data", "type": "bytes", "size": 0}` → error
   - **Negative - bytes with excessive size**: `{"name": "data", "type": "bytes", "size": 100000}` → error
   - **Negative - size on non-bytes**: `{"name": "x", "type": "uint32", "size": 4}` → warning or error
   - **Negative - duplicate interface names** → error
   - **Negative - duplicate attribute names** within same interface → error
   - **Negative - invalid attribute name**: name starting with digit, containing special chars → error
   - **Negative - interface name too long**: name ≥ 64 characters → error
   - **Negative - missing required fields**: no `name`, no `type` → error
   - **Negative - non-object top level**: JSON array instead of object → error
3. Write a small helper to create temporary JSON files for negative tests, or use `io.StringIO`.

---

## Test Strategy

- Run `python3 scripts/test_validation.py` from the project root
- All tests must pass (`python3 -m unittest scripts/test_validation.py -v`)
- Manually run `python3 scripts/schema.py config/example_interfaces.json` and verify "Validation OK"

---

## Acceptance Criteria

- [ ] `python3 scripts/schema.py config/example_interfaces.json` prints "Validation OK" and exits 0
- [ ] All negative test cases produce clear error messages containing the offending field name
- [ ] `bytes` size > 65536 is rejected with a clear message
- [ ] Interface name ≥ 64 characters is rejected
- [ ] All validation tests pass
- [ ] Zero external pip packages used (verify with `pip freeze` in a fresh venv)
