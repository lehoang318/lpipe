# Iteration 1: Config & Schema Changes

## Goal
Update the JSON config format to require a top-level `"name"` field and create new example configs (`hvac.json`, `ego.json`). Update Python validation in `schema.py` and its tests.

## Scope

### 1.1 Update `schema.py`

**Config dataclass change:**
- Add `name: str` field to the `Config` dataclass:
  ```python
  @dataclass
  class Config:
      version: str
      name: str              # NEW
      interfaces: List[Interface] = field(default_factory=list)
  ```
- Note: `name` has no default, so it must come before `interfaces` (which has a default). This ordering is correct per Python dataclass rules.

**Validation function changes:**
- Add `_check_name(data: Dict[str, Any]) -> Optional[str]`:
  - `"name"` key must exist and be a non-empty string
  - Length must be 1–63 characters
  - Must be a valid C identifier (`is_valid_c_identifier` reused)
  - Return error if missing, empty, too long, or invalid

- Update `validate_config()`:
  - Call `_check_name(data)` after version check (after line ~350), before interfaces check
  - Pass `name` to the `Config` constructor: `Config(version="1", name=data["name"], interfaces=interfaces)` at line 402

**No changes to:**
- `Attribute` dataclass
- `Interface` dataclass
- Existing validation helpers (`_check_top_level`, `_check_version`, `_check_interfaces_array`, etc.)
- `compute_struct_layout` and layout computation

### 1.2 Create `config/hvac.json`

```json
{
  "version": "1",
  "name": "hvac",
  "interfaces": [
    {
      "name": "temperature",
      "max_records": 64,
      "attributes": [
        { "name": "value", "type": "float32" }
      ]
    },
    {
      "name": "humidity",
      "max_records": 64,
      "attributes": [
        { "name": "value", "type": "float32" }
      ]
    },
    {
      "name": "air_quality",
      "max_records": 64,
      "attributes": [
        { "name": "value", "type": "uint32" }
      ]
    }
  ]
}
```

Design notes:
- Owned by `bcm` node
- Three simple scalar interfaces: temperature (float32), humidity (float32), air_quality (uint32)
- Each interface has a single `value` attribute
- 64 max records each — modest buffer size for sensor data

### 1.3 Create `config/ego.json`

```json
{
  "version": "1",
  "name": "ego",
  "interfaces": [
    {
      "name": "wheel_speeds",
      "max_records": 64,
      "attributes": [
        { "name": "fl", "type": "float32" },
        { "name": "fr", "type": "float32" },
        { "name": "rl", "type": "float32" },
        { "name": "rr", "type": "float32" }
      ]
    },
    {
      "name": "brake_states",
      "max_records": 64,
      "attributes": [
        { "name": "fl", "type": "uint8" },
        { "name": "fr", "type": "uint8" },
        { "name": "rl", "type": "uint8" },
        { "name": "rr", "type": "uint8" }
      ]
    }
  ]
}
```

Design notes:
- Owned by `esp` node
- `wheel_speeds`: 4× float32 (one per wheel), packed into a single struct
- `brake_states`: 4× uint8 (one per wheel), packed into a single struct
- This is cleaner than 8 separate interfaces — groups related data

### 1.4 Update `scripts/test_validation.py`

**Add positive tests:**
- `test_config_with_name` — valid config with `"name"` field parses correctly, `cfg.name` equals expected value
- `test_name_valid_underscore` — config with `"name": "hvac_system"` passes (valid C identifier with underscore)
- `test_name_valid_uppercase` — config with `"name": "Hvac"` passes (uppercase is valid in C identifiers)
- Update existing `_VALID_CONFIG` dict to include `"name"` field (modify the base config constant)

**Add negative tests (name field):**
- `test_missing_name` — config without `"name"` key fails with "Config name must be"
- `test_empty_name` — config with `"name": ""` fails with "non-empty"
- `test_name_too_long` — config with 64-char name fails with "too long" (63 chars passes, 64 chars fails)
- `test_name_not_c_identifier_digit` — config with `"name": "1bad"` fails with "not a valid C identifier"
- `test_name_not_c_identifier_special` — config with `"name": "bad-name!"` fails with "not a valid C identifier"

**Update existing tests:**
- All tests that use `_VALID_CONFIG` need the `"name"` field added
- Tests like `test_all_max_records_within_sum_limit` need `"name"` added to their modified configs
- Every negative test that modifies `_VALID_CONFIG` must preserve the `"name"` field unless the test is specifically about the name field

### 1.5 Cleanup

- **Do NOT delete `config/example_interfaces.json`** — it is still used by the root `CMakeLists.txt` (`generate_lpipe` target). It will be removed (or kept as a legacy reference) in Iteration 2 when the old CMake target is removed.
- Update `.gitignore` if needed (no changes expected)

## Test Strategy

### Schema Validation Tests
| Test | Description | Expected Outcome |
|------|-------------|-----------------|
| `test_config_with_name` | Valid config with `"name": "hvac"` | `Config.name == "hvac"` |
| `test_name_valid_underscore` | Config with `"name": "hvac_system"` | Validation passes |
| `test_missing_name` | Config without `"name"` key | Validation fails, "Config name must be" |
| `test_empty_name` | Config with `"name": ""` | Validation fails, "non-empty" |
| `test_name_too_long` | Config with 64-char name (63 passes, 64 fails) | Validation fails, "too long" |
| `test_name_not_c_identifier_digit` | Config with `"name": "1bad"` | Validation fails, "not a valid C identifier" |
| `test_name_not_c_identifier_special` | Config with `"name": "bad-name!"` | Validation fails, "not a valid C identifier" |
| All existing positive tests | Updated to include `"name"` field in `_VALID_CONFIG` | Pass as before |

## Output Artifacts
| Artifact | Action |
|----------|--------|
| `config/hvac.json` | CREATE |
| `config/ego.json` | CREATE |
| `scripts/schema.py` | MODIFY (add `name` to `Config`, add `_check_name`, update `validate_config`) |
| `scripts/test_validation.py` | MODIFY (add name-related tests, update `_VALID_CONFIG`, update existing tests) |

## Dependencies
- None (this is the first iteration)

## Risk Assessment
- **Low risk**: Only Python code changes. No C++ code affected yet.
- Adding `"name"` to `_VALID_CONFIG` in tests is a mechanical change — easy to do.
- The `is_valid_c_identifier` function is already tested and reused for name validation.
- `config/example_interfaces.json` is NOT deleted in this iteration to avoid breaking the build. It will be handled in Iteration 2.
