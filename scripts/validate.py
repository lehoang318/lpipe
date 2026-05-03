#!/usr/bin/env python3
"""
lpipe JSON configuration validator.

Validates a JSON configuration file according to the lpipe schema.
Returns None on success, raises ValueError on failure.
"""

import json
import re
import sys

VALID_TYPES = {"uint8", "uint32", "int32", "float32", "bytes"}
C_IDENTIFIER_RE = re.compile(r'^[a-zA-Z_][a-zA-Z0-9_]*$')

ALLOWED_INTERFACE_KEYS = {"name", "max_records", "fields"}
ALLOWED_FIELD_KEYS = {"name", "type", "size"}


def validate_config(path: str) -> None:
    """Validate the config at path. Returns None on success, raises ValueError on failure."""
    try:
        with open(path, 'r') as f:
            config = json.load(f)
    except json.JSONDecodeError as e:
        raise ValueError(f"Invalid JSON: {e}")
    except FileNotFoundError as e:
        raise ValueError(f"File not found: {e}")

    if not isinstance(config, dict):
        raise ValueError("Root must be a JSON object")

    # Check for unsupported keys at root level
    for key in config:
        if key != "interfaces":
            raise ValueError(f"Unsupported key at root: '{key}'")

    if "interfaces" not in config:
        raise ValueError("Root object must contain 'interfaces' key")

    interfaces = config["interfaces"]
    if not isinstance(interfaces, list):
        raise ValueError("'interfaces' must be an array")
    if len(interfaces) == 0:
        raise ValueError("'interfaces' array must not be empty")

    interface_names = set()

    for i, iface in enumerate(interfaces):
        if not isinstance(iface, dict):
            raise ValueError(f"Interface at index {i} must be an object")

        # Check for unsupported keys
        for key in iface:
            if key not in ALLOWED_INTERFACE_KEYS:
                raise ValueError(f"Interface at index {i}: unsupported key '{key}'")

        # name
        if "name" not in iface:
            raise ValueError(f"Interface at index {i}: missing 'name'")
        name = iface["name"]
        if not isinstance(name, str) or len(name) == 0:
            raise ValueError(f"Interface at index {i}: 'name' must be a non-empty string")
        if len(name) > 63:
            raise ValueError(f"Interface at index {i}: 'name' length exceeds 63 characters")
        if not C_IDENTIFIER_RE.match(name):
            raise ValueError(f"Interface at index {i}: 'name' '{name}' is not a valid C identifier")
        if name in interface_names:
            raise ValueError(f"Duplicate interface name '{name}' at index {i}")
        interface_names.add(name)

        # max_records
        if "max_records" not in iface:
            raise ValueError(f"Interface '{name}': missing 'max_records'")
        max_records = iface["max_records"]
        if not isinstance(max_records, int) or isinstance(max_records, bool):
            raise ValueError(f"Interface '{name}': 'max_records' must be an integer")
        if max_records < 1 or max_records > 1_000_000:
            raise ValueError(f"Interface '{name}': 'max_records' must be between 1 and 1,000,000")

        # fields
        if "fields" not in iface:
            raise ValueError(f"Interface '{name}': missing 'fields'")
        fields = iface["fields"]
        if not isinstance(fields, list):
            raise ValueError(f"Interface '{name}': 'fields' must be an array")
        if len(fields) == 0:
            raise ValueError(f"Interface '{name}': 'fields' array must not be empty")

        field_names = set()
        for j, field in enumerate(fields):
            if not isinstance(field, dict):
                raise ValueError(f"Interface '{name}', field at index {j}: must be an object")

            # Check for unsupported keys
            for key in field:
                if key not in ALLOWED_FIELD_KEYS:
                    raise ValueError(f"Interface '{name}', field at index {j}: unsupported key '{key}'")

            # name
            if "name" not in field:
                raise ValueError(f"Interface '{name}', field at index {j}: missing 'name'")
            fname = field["name"]
            if not isinstance(fname, str) or len(fname) == 0:
                raise ValueError(f"Interface '{name}', field at index {j}: 'name' must be a non-empty string")
            if not C_IDENTIFIER_RE.match(fname):
                raise ValueError(f"Interface '{name}', field at index {j}: 'name' '{fname}' is not a valid C identifier")
            if fname in field_names:
                raise ValueError(f"Interface '{name}', field at index {j}: duplicate field name '{fname}'")
            field_names.add(fname)

            # type
            if "type" not in field:
                raise ValueError(f"Interface '{name}', field at index {j}: missing 'type'")
            ftype = field["type"]
            if ftype not in VALID_TYPES:
                raise ValueError(f"Interface '{name}', field at index {j}: unsupported type '{ftype}'")

            # size (required for bytes type)
            if ftype == "bytes":
                if "size" not in field:
                    raise ValueError(f"Interface '{name}', field at index {j}: 'bytes' type requires 'size'")
                size = field["size"]
                if not isinstance(size, int) or isinstance(size, bool):
                    raise ValueError(f"Interface '{name}', field at index {j}: 'size' must be an integer")
                if size < 1 or size > 65535:
                    raise ValueError(f"Interface '{name}', field at index {j}: 'size' must be between 1 and 65535")


def main() -> int:
    if len(sys.argv) != 2:
        print("Usage: python3 validate.py <path_to_config.json>", file=sys.stderr)
        return 1
    try:
        validate_config(sys.argv[1])
        return 0
    except ValueError as e:
        print(f"Validation error: {e}", file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
