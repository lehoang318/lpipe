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
