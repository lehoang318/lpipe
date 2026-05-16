# Iteration 1 Findings — 2026-05-16 Review

## Critical

### C1. Deleting `config/example_interfaces.json` breaks the build (lines 27, 130)
**Section**: §1.5 Cleanup (lines 128-131)
**Issue**: The plan says to delete `config/example_interfaces.json`. However, the root `CMakeLists.txt` (line 15-28) has a `generate_lpipe` custom target that depends on this file and runs `lpipe_gen.py` against it. Until Iteration 2 creates the new `generate_lpipe_hvac` and `generate_lpipe_ego` targets, deleting this file will break the build. The deletion must happen in Iteration 2, not Iteration 1, or at minimum simultaneously with the CMake changes in Iteration 2.

## Major

### M1. `_check_name` validation — `is_valid_c_identifier` allows Python keywords (line 23-24)
**Section**: §1.1, `_check_name` function
**Issue**: The plan says `_check_name` should use `is_valid_c_identifier` (reused from existing validation). However, the existing `is_valid_c_identifier` function allows Python keywords like `"class"`, `"for"`, etc. (as shown in existing `test_validation.py` line 569-587, `"class"` is accepted). While `class` is a valid C identifier in some contexts (it's a C++ keyword but would be escaped in generated code), config names like `"class"` would produce `namespace lpipe_gen_class` and `kShmName = "/lpipe_class"`. The former is invalid C++, and the lpipe_gen.py template would need to handle this. The validation should either reject C++ keywords or the generator should handle them.

### M2. `schema.py` `Config` dataclass field ordering (line 12-13)
**Section**: §1.1, Config dataclass change
**Issue**: The plan shows the Config dataclass as:
```python
@dataclass
class Config:
    version: str
    name: str              # NEW
    interfaces: List[Interface] = field(default_factory=list)
```
However, in Python dataclasses, fields with defaults must come after fields without defaults. Since `interfaces` has a default (`field(default_factory=list)`) and `name` does not, `name` must come before `interfaces`. This is correct as shown. But the current `Config` dataclass has `version: str` without a default and `interfaces: List[Interface] = field(default_factory=list)` — adding `name: str` between them (with no default) is valid. Good. However, note that the current schema.py (line 50-52) doesn't have a `name` field yet.

### M3. Test for `name_too_long` says "64-char name" but limit is 63 (line 121)
**Section**: §1.4, test descriptions (line 121)
**Issue**: The plan says `test_name_too_long` uses "config with 64-char name fails with 'too long'". But the validation rule says names must be ≤ 63 characters (matching the `InterfaceDesc.name[64]` C array with room for null terminator). The test is correct — a 64-char name should fail. But the test description is slightly ambiguous: it should clarify that 63 chars passes, 64 chars fails.

### M4. Negative tests for `name` field — "name" is top-level, not per-interface (lines 119-123)
**Section**: §1.4
**Issue**: The negative tests for the `name` field are listed as:
- `test_missing_name` — config without `"name"` fails
- `test_empty_name` — config with `"name": ""` fails
- `test_name_too_long` — 64-char name fails
- `test_name_not_c_identifier` — `"1bad"` or `"bad-name!"` fails

These are correct, but there's no test for `name` containing hyphens (like `"my-conn"`) which would fail C identifier validation. The example `"bad-name!"` tests special characters but not purely hyphenated names.

## Minor

### m1. `_VALID_CONFIG` in test_validation.py needs updating (line 125)
**Section**: §1.4, "Update existing tests" (line 124-126)
**Issue**: The plan says "All tests that use `_VALID_CONFIG` need the `"name"` field added." This is correct but should also note that the `_VALID_CONFIG` dict in `test_validation.py` (line 51-73) doesn't have a `"name"` key. Every test that uses `_make_config(_VALID_CONFIG)` will fail unless the `"name"` field is added. There are many negative tests that modify `_VALID_CONFIG` — each modification must preserve the `"name"` field.

### m2. `_check_name` should be called after `_check_version` (line 28)
**Section**: §1.1
**Issue**: The plan says to call `_check_name(data)` "after version check" in the `validate_config()` function. This is the correct order, but the exact line number in schema.py where this call should be inserted needs to be identified. Currently, `_check_version()` is called at line 348-350 in schema.py, and `_check_interfaces_array()` at line 354-356. The name check should go between these (after version, before interfaces).

### m3. No test for `name` field with valid hyphen-less special chars
**Issue**: The test plan doesn't include a positive test for a config name like `"hvac_system"` (with underscore) or `"Hvac"` (with uppercase). These are valid C identifiers and should pass.

### m4. The `Config` dataclass addition requires updating the `validate_config()` return statement (line 402 of schema.py)
**Section**: §1.1
**Issue**: The current `validate_config()` returns `Config(version="1", interfaces=interfaces)` at line 402. The plan needs to update this to `Config(version="1", name=data["name"], interfaces=interfaces)`. This is implied but not explicitly stated.