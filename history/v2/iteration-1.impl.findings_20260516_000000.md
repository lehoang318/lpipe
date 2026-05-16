# Iteration 1 Implementation Findings

**Date:** 2026-05-16
**Reviewer:** Peer Developer
**Files Reviewed:**
- `scripts/schema.py`
- `config/hvac.json`
- `config/ego.json`
- `scripts/test_validation.py`
- `iteration-1.md` (plan)

---

## Summary

| Category | Count | Severity |
|----------|-------|----------|
| Bugs / Build Breakers | 1 | **HIGH** |
| Missing Tests | 3 | Medium |
| Future Iteration Risks | 1 | Medium |
| Style / Minor | 1 | Low |

Overall: **4 findings** requiring attention. The implementation is otherwise faithful to the plan.

---

## Findings

### 1. [HIGH] `config/example_interfaces.json` will break the build

**File:** `config/example_interfaces.json`
**Plan says:** "Do NOT delete `config/example_interfaces.json` — it is still used by the root `CMakeLists.txt`"

**Problem:** `example_interfaces.json` does **not** have a `"name"` field. Since `schema.py` now requires it (via `_check_name()`), any CMake target that validates this file with `schema.py` will fail with:

```
ERROR: Config name must be a non-empty string
```

Confirmed: `CMakeLists.txt` references this file at lines 18 and 22 in a `generate_lpipe` target that invokes the schema validator.

**Fix:** Add `"name": "example_interfaces"` (or similar) to `config/example_interfaces.json`. The plan's intent was to avoid breaking the build, but this change inadvertently does exactly that.

---

### 2. [Medium] Missing test: 63-character name (boundary pass)

**File:** `scripts/test_validation.py`
**Plan says:** "63 chars passes, 64 chars fails"

**Problem:** `test_name_too_long` tests that a 64-char name fails, but there is no test confirming that exactly 63 characters **passes**. This is the upper boundary of the valid range and should be explicitly tested.

**Fix:** Add a positive test:
```python
def test_name_max_length_63(self) -> None:
    """Name at exactly 63 characters (max) should pass."""
    data = {
        "version": "1",
        "name": "a" * 63,
        "interfaces": [
            {
                "name": "iface1",
                "max_records": 10,
                "attributes": [{"name": "x", "type": "uint8"}],
            }
        ],
    }
    path = _make_config(data)
    try:
        cfg = schema.validate_config(path)
        self.assertEqual(len(cfg.name), 63)
    finally:
        _del_tmp(path)
```

---

### 3. [Medium] Missing test: `name` field with non-string type

**File:** `scripts/test_validation.py`

**Problem:** `_check_name()` correctly rejects non-string types (`not isinstance(name, str)`), but no test covers this. Specifically missing:
- `"name": 123` (integer)
- `"name": true` (boolean)
- `"name": null` (JSON null)
- `"name": ["hvac"]` (array)

**Fix:** Add at least one test, e.g.:
```python
def test_name_not_a_string(self) -> None:
    data = {
        "version": "1",
        "name": 123,
        "interfaces": [
            {"name": "iface1", "max_records": 10,
             "attributes": [{"name": "x", "type": "uint8"}]}
        ],
    }
    self._assert_fails(data, "Config name must be")
```

---

### 4. [Medium] `test_python_keyword_interface_name` may cause issues in code generation

**File:** `scripts/test_validation.py`, line 715-734

**Problem:** The test accepts `"class"` as a valid interface name because it is a valid C identifier. While this is correct per the spec, `class` is a **C++ keyword**. When `lpipe_gen.py` generates C++ code, an interface named `class` will produce invalid C++ (e.g., `struct class { ... }`).

**Impact:** Not a bug for Iteration 1 (validation-only), but this will surface as a code generation bug in a future iteration. The validation layer should either:
- Reject C++ keywords in addition to checking C identifier validity, or
- The code generator should prefix/escape such names.

**Recommendation:** Add a TODO comment on this test noting the future code generation concern, or add a note in `architecture.md` about C++ keyword handling.

---

### 5. [Low] `test_name_valid_uppercase` only tests mixed case

**File:** `scripts/test_validation.py`, line 115-133

**Problem:** The test uses `"name": "Hvac"` (title case), not a fully uppercase name like `"HVAC"`. While `"Hvac"` does exercise the uppercase code path, a fully uppercase name would be a more thorough test of the C identifier check.

**Impact:** Minimal — `"Hvac"` is sufficient to prove the validator doesn't reject uppercase letters. Suggest renaming to `"HVAC_SYSTEM"` or adding a separate test if desired.

---

## Plan Compliance Matrix

| Plan Item | Implemented? | Notes |
|-----------|:-----------:|-------|
| Add `name: str` to `Config` dataclass | Yes | Correct ordering (before `interfaces`) |
| Add `_check_name()` validation | Yes | All checks present |
| Call `_check_name()` after version check | Yes | Step "2b" at line 367 |
| Pass `name` to `Config` constructor | Yes | Line 421 |
| Create `config/hvac.json` | Yes | Exact match |
| Create `config/ego.json` | Yes | Exact match |
| Do NOT delete `example_interfaces.json` | Yes | But it's now invalid (see Finding 1) |
| `test_config_with_name` | Yes | |
| `test_name_valid_underscore` | Yes | |
| `test_name_valid_uppercase` | Yes | |
| Update `_VALID_CONFIG` with `"name"` | Yes | |
| `test_missing_name` | Yes | |
| `test_empty_name` | Yes | |
| `test_name_too_long` | Yes | But missing 63-char pass test |
| `test_name_not_c_identifier_digit` | Yes | |
| `test_name_not_c_identifier_special` | Yes | |
| All existing tests preserve `"name"` | Yes | |

---

## Recommendations

1. **Immediately fix Finding 1** — Add `"name"` to `example_interfaces.json` before merging, or the build will break.
2. **Add the missing boundary and type tests** (Findings 2 & 3) to improve coverage.
3. **Document the C++ keyword concern** (Finding 4) so it isn't forgotten during code generation work.
