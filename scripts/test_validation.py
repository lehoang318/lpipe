#!/usr/bin/env python3
"""
Comprehensive test suite for lpipe JSON config validation.

Tests both positive (valid) and negative (invalid) configurations.
Uses only Python standard library (unittest + json + tempfile).
"""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

# Add parent of scripts/ to sys.path so we can import schema
_SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(_SCRIPT_DIR))

import schema  # noqa: E402


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def _make_config(data: dict) -> str:
    """Write *data* as JSON to a temporary file and return the path."""
    tmp = tempfile.NamedTemporaryFile(
        mode="w",
        suffix=".json",
        delete=False,
    )
    json.dump(data, tmp)
    tmp.close()
    return tmp.name


def _del_tmp(path: str) -> None:
    """Remove a temporary file, ignoring errors."""
    try:
        os.unlink(path)
    except OSError:
        pass


# ---------------------------------------------------------------------------
# Shared valid base config
# ---------------------------------------------------------------------------

_VALID_CONFIG = {
    "version": "1",
    "name": "test_cfg",
    "interfaces": [
        {
            "name": "vehicle_state",
            "max_records": 64,
            "attributes": [
                {"name": "speed_mps", "type": "float32"},
                {"name": "gear", "type": "uint8"},
                {"name": "rpm", "type": "uint32"},
                {"name": "flags", "type": "uint8"},
            ],
        },
        {
            "name": "diagnostics",
            "max_records": 128,
            "attributes": [
                {"name": "error_code", "type": "uint32"},
                {"name": "severity", "type": "uint8"},
                {"name": "message", "type": "bytes", "size": 512},
            ],
        },
    ],
}


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------


class TestValidationPositive(unittest.TestCase):
    """Positive test — valid config must parse without errors."""

    def test_config_with_name(self) -> None:
        """Valid config with name field parses correctly, cfg.name matches."""
        path = _make_config(_VALID_CONFIG)
        try:
            cfg = schema.validate_config(path)
            self.assertEqual(cfg.name, "test_cfg")
        finally:
            _del_tmp(path)

    def test_name_valid_underscore(self) -> None:
        """Name with underscore is a valid C identifier."""
        data = {
            "version": "1",
            "name": "hvac_system",
            "interfaces": [
                {
                    "name": "sensor",
                    "max_records": 10,
                    "attributes": [{"name": "val", "type": "uint8"}],
                }
            ],
        }
        path = _make_config(data)
        try:
            cfg = schema.validate_config(path)
            self.assertEqual(cfg.name, "hvac_system")
        finally:
            _del_tmp(path)

    def test_name_valid_uppercase(self) -> None:
        """Name with uppercase letters is a valid C identifier."""
        data = {
            "version": "1",
            "name": "Hvac",
            "interfaces": [
                {
                    "name": "sensor",
                    "max_records": 10,
                    "attributes": [{"name": "val", "type": "uint8"}],
                }
            ],
        }
        path = _make_config(data)
        try:
            cfg = schema.validate_config(path)
            self.assertEqual(cfg.name, "Hvac")
        finally:
            _del_tmp(path)

    def test_name_63_chars_passes(self) -> None:
        """A 63-character name (boundary) must be accepted."""
        name = "a" * 63  # exactly 63 chars
        data = {
            "version": "1",
            "name": name,
            "interfaces": [
                {
                    "name": "sensor",
                    "max_records": 10,
                    "attributes": [{"name": "val", "type": "uint8"}],
                }
            ],
        }
        path = _make_config(data)
        try:
            cfg = schema.validate_config(path)
            self.assertEqual(cfg.name, name)
        finally:
            _del_tmp(path)

    def test_valid_config(self) -> None:
        path = _make_config(_VALID_CONFIG)
        try:
            cfg = schema.validate_config(path)
            self.assertIsInstance(cfg, schema.Config)
            self.assertEqual(cfg.version, "1")
            self.assertEqual(cfg.name, "test_cfg")
            self.assertEqual(len(cfg.interfaces), 2)

            # vehicle_state
            vs = cfg.interfaces[0]
            self.assertEqual(vs.name, "vehicle_state")
            self.assertEqual(vs.max_records, 64)
            self.assertEqual(len(vs.attributes), 4)
            self.assertEqual(vs.attributes[0].name, "speed_mps")
            self.assertEqual(vs.attributes[0].type, "float32")
            self.assertEqual(vs.attributes[0].size, 0)

            # diagnostics
            diag = cfg.interfaces[1]
            self.assertEqual(diag.name, "diagnostics")
            self.assertEqual(diag.max_records, 128)
            self.assertEqual(len(diag.attributes), 3)
            self.assertEqual(diag.attributes[2].name, "message")
            self.assertEqual(diag.attributes[2].type, "bytes")
            self.assertEqual(diag.attributes[2].size, 512)
        finally:
            _del_tmp(path)


class TestValidationNegative(unittest.TestCase):
    """Negative tests — invalid configs must fail validation."""

    def _assert_fails(self, data: dict, expected_substr: str = "") -> None:
        import io
        from unittest.mock import patch
        path = _make_config(data)
        try:
            with patch("sys.stderr", new=io.StringIO()) as fake_stderr:
                with self.assertRaises(SystemExit) as ctx:
                    schema.validate_config(path)
                self.assertEqual(ctx.exception.code, 1)
                if expected_substr:
                    stderr_output = fake_stderr.getvalue()
                    self.assertIn(expected_substr, stderr_output,
                                  f"Expected '{expected_substr}' in stderr, "
                                  f"got: {stderr_output}")
        finally:
            _del_tmp(path)

    # ----- 1. Empty interfaces array -----

    def test_empty_interfaces(self) -> None:
        data = {"version": "1", "name": "test_cfg", "interfaces": []}
        self._assert_fails(data, "non-empty array")

    # ----- 2. Empty attributes list -----

    def test_empty_attributes(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [],
                }
            ],
        }
        self._assert_fails(data, "empty attribute list")

    # ----- 3. Unsupported type -----

    def test_unsupported_type(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [
                        {"name": "val", "type": "float64"},
                    ],
                }
            ],
        }
        self._assert_fails(data, "unsupported type")

    # ----- 4. Invalid max_records (0) -----

    def test_max_records_zero(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 0,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "max_records")

    # ----- 5. Invalid max_records (negative) -----

    def test_max_records_negative(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": -1,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "max_records")

    # ----- 6. Invalid max_records (too large) -----

    def test_max_records_too_large(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 999999,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "max_records")

    # ----- 7. Bytes without size -----

    def test_bytes_without_size(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "data", "type": "bytes"}],
                }
            ],
        }
        self._assert_fails(data, "requires a 'size'")

    # ----- 8. Bytes with zero size -----

    def test_bytes_zero_size(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [
                        {"name": "data", "type": "bytes", "size": 0}
                    ],
                }
            ],
        }
        self._assert_fails(data, "size")

    # ----- 9. Bytes with excessive size -----

    def test_bytes_excessive_size(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [
                        {"name": "data", "type": "bytes", "size": 100000}
                    ],
                }
            ],
        }
        self._assert_fails(data, "size")

    # ----- 10. Size on non-bytes type -----

    def test_size_on_non_bytes(self) -> None:
        import io
        from unittest.mock import patch
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [
                        {"name": "x", "type": "uint32", "size": 4}
                    ],
                }
            ],
        }
        # This should produce a warning but not fail — size on non-bytes is a warning
        path = _make_config(data)
        try:
            with patch("sys.stderr", new=io.StringIO()) as fake_stderr:
                cfg = schema.validate_config(path)
                self.assertIsInstance(cfg, schema.Config)
                self.assertIn("WARNING", fake_stderr.getvalue())
                self.assertIn("size field is ignored", fake_stderr.getvalue())
        finally:
            _del_tmp(path)

    # ----- 11. Duplicate interface names -----

    def test_duplicate_interface_names(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                },
                {
                    "name": "iface1",
                    "max_records": 20,
                    "attributes": [{"name": "y", "type": "uint32"}],
                },
            ],
        }
        self._assert_fails(data, "Duplicate interface name")

    # ----- 12. Duplicate attribute names within same interface -----

    def test_duplicate_attribute_names(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [
                        {"name": "x", "type": "uint8"},
                        {"name": "x", "type": "uint32"},
                    ],
                }
            ],
        }
        self._assert_fails(data, "duplicate attribute name")

    # ----- 13. Invalid attribute name (starts with digit) -----

    def test_invalid_attribute_name_digit(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "1bad", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "not a valid C identifier")

    # ----- 14. Invalid attribute name (special chars) -----

    def test_invalid_attribute_name_special_chars(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "bad-name!", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "not a valid C identifier")

    # ----- 15. Interface name too long (>= 64 chars) -----

    def test_interface_name_too_long(self) -> None:
        name = "a" * 64  # 64 chars — exceeds max of 63
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": name,
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "too long")

    # ----- 16. Missing required fields (no name) -----

    def test_missing_attribute_name(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"type": "uint8"}],  # no "name"
                }
            ],
        }
        self._assert_fails(data, "attribute name")

    # ----- 17. Missing required fields (no type) -----

    def test_missing_attribute_type(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x"}],  # no "type"
                }
            ],
        }
        self._assert_fails(data, "type must be a non-empty string")

    # ----- 18. Non-object top level (JSON array) -----

    def test_non_object_top_level(self) -> None:
        data = ["not", "an", "object"]
        self._assert_fails(data, "Config must be a JSON object")

    # ----- 19. Invalid interface name (starts with digit) -----

    def test_invalid_interface_name_digit(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "1interface",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "not a valid C identifier")

    # ----- 20. Empty interface name -----

    def test_empty_interface_name(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "Interface name")

    # ----- 21. Float max_records -----

    def test_float_max_records(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 64.0,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "max_records must be an integer")

    # ----- 22. Bool max_records (true) -----

    def test_bool_max_records(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": True,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "max_records must be an integer")

    # ----- 23. Negative bytes size -----

    def test_negative_bytes_size(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [
                        {"name": "buf", "type": "bytes", "size": -1}
                    ],
                }
            ],
        }
        self._assert_fails(data, "size must be in")

    # ----- 24. Too many interfaces (> 64) -----

    def test_too_many_interfaces(self) -> None:
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": f"iface{i}",
                    "max_records": 1,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
                for i in range(65)
            ],
        }
        self._assert_fails(data, "exceeds maximum")

    # ----- 25. Missing version field -----

    def test_missing_version(self) -> None:
        data = {
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "Unsupported config version")

    # ----- 26. Name field tests -----

    def test_missing_name(self) -> None:
        data = {
            "version": "1",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "Config name must be")

    def test_empty_name(self) -> None:
        data = {
            "version": "1",
            "name": "",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "non-empty")

    def test_name_too_long(self) -> None:
        data = {
            "version": "1",
            "name": "a" * 64,
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "too long")

    def test_name_not_c_identifier_digit(self) -> None:
        data = {
            "version": "1",
            "name": "1bad",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "not a valid C identifier")

    def test_name_not_string_int(self) -> None:
        """Config name must be a string (integer fails)."""
        data = {
            "version": "1",
            "name": 123,
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "non-empty string")

    def test_name_not_string_null(self) -> None:
        """Config name must be a string (null fails)."""
        data = {
            "version": "1",
            "name": None,
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "non-empty string")

    def test_name_not_c_identifier_special(self) -> None:
        data = {
            "version": "1",
            "name": "bad-name!",
            "interfaces": [
                {
                    "name": "iface1",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        self._assert_fails(data, "not a valid C identifier")

    # ----- 27. Total SHM size exceeds 1 GiB -----

    def test_total_shm_exceeds_1gib(self) -> None:
        # Single interface with max-size bytes attribute and many records
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "big_iface",
                    "max_records": 16384,
                    "attributes": [
                        {"name": "payload", "type": "bytes", "size": 65536},
                    ],
                }
            ],
        }
        self._assert_fails(data, "1 GiB limit")


class TestValidationEdgeCase(unittest.TestCase):
    """Edge case tests that require special setup (files, etc.)."""

    def test_non_existent_file(self) -> None:
        import io
        from unittest.mock import patch
        with patch("sys.stderr", new=io.StringIO()) as fake_stderr:
            with self.assertRaises(SystemExit) as ctx:
                schema.validate_config(
                    "/tmp/__lpipe_nonexistent_test_file__.json"
                )
            self.assertEqual(ctx.exception.code, 1)
            self.assertIn("ERROR:", fake_stderr.getvalue())

    def test_malformed_json(self) -> None:
        import io
        from unittest.mock import patch
        tmp = tempfile.NamedTemporaryFile(mode="w", suffix=".json", delete=False)
        tmp.write('{"broken":')
        tmp.close()
        try:
            with patch("sys.stderr", new=io.StringIO()) as fake_stderr:
                with self.assertRaises(SystemExit) as ctx:
                    schema.validate_config(tmp.name)
                self.assertEqual(ctx.exception.code, 1)
                self.assertIn("Invalid JSON", fake_stderr.getvalue())
        finally:
            _del_tmp(tmp.name)

    def test_python_keyword_interface_name(self) -> None:
        """Python keywords are valid C identifiers, so they must be accepted."""
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": "class",
                    "max_records": 10,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
            ],
        }
        path = _make_config(data)
        try:
            cfg = schema.validate_config(path)
            self.assertIsInstance(cfg, schema.Config)
            self.assertEqual(cfg.interfaces[0].name, "class")
        finally:
            _del_tmp(path)

    def test_all_max_records_within_sum_limit(self) -> None:
        """Maximum possible sum (64*65536=4,194,304 << 2^31) must pass."""
        data = {
            "version": "1",
            "name": "test_cfg",
            "interfaces": [
                {
                    "name": f"iface{i}",
                    "max_records": 65536,
                    "attributes": [{"name": "x", "type": "uint8"}],
                }
                for i in range(64)
            ],
        }
        path = _make_config(data)
        try:
            cfg = schema.validate_config(path)
            self.assertIsInstance(cfg, schema.Config)
            self.assertEqual(len(cfg.interfaces), 64)
        finally:
            _del_tmp(path)


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------


if __name__ == "__main__":
    unittest.main()
