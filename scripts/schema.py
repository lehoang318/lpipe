#!/usr/bin/env python3
"""
lpipe JSON Schema Validator

Parses and validates lpipe interface configuration JSON files
according to the rules defined in architecture.md §8.2.
Uses only Python standard library modules.
"""

import json
import sys
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional

# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------

SUPPORTED_TYPES = {"uint8", "uint32", "int32", "float32", "bytes"}
FIXED_SIZE_TYPES = {"uint8", "uint32", "int32", "float32"}

MAX_INTERFACES = 64
MAX_RECORDS = 65536
MAX_BYTES_SIZE = 65536
MAX_INTERFACE_NAME_LEN = 63

SIZEOF_MAP = {"uint8": 1, "uint32": 4, "int32": 4, "float32": 4}
ALIGN_MAP = {"uint8": 1, "uint32": 4, "int32": 4, "float32": 4, "bytes": 1}

# ---------------------------------------------------------------------------
# Data classes
# ---------------------------------------------------------------------------


@dataclass
class Attribute:
    name: str
    type: str
    size: int = 0


@dataclass
class Interface:
    name: str
    max_records: int
    attributes: List[Attribute] = field(default_factory=list)


@dataclass
class Config:
    version: str
    name: str
    interfaces: List[Interface] = field(default_factory=list)


# ---------------------------------------------------------------------------
# Helper: C identifier check
# ---------------------------------------------------------------------------

# Valid C identifiers: [_a-zA-Z][_a-zA-Z0-9]* (plus we disallow leading underscore
# for interface names to avoid reserved identifiers, but the spec says "valid C
# identifier" which includes leading underscore technically).
# We'll use Python's str.isidentifier() which is broadly compatible with C
# identifier rules for the ASCII subset, plus we check it's not empty and
# doesn't start with a digit (which isidentifier allows for some unicode cases).
def is_valid_c_identifier(name: str) -> bool:
    """Return True if *name* is a valid C identifier."""
    if not name:
        return False
    if not name.isidentifier():
        return False
    # Python allows some non-ASCII identifiers that C doesn't.
    # Be strict: only ASCII letters, digits, and underscore.
    for i, ch in enumerate(name):
        if ch.isalpha() or ch == "_":
            continue
        if ch.isdigit() and i > 0:
            continue
        return False
    return True


# ---------------------------------------------------------------------------
# Layout computation helpers (shared with lpipe_gen.py)
# ---------------------------------------------------------------------------


def align_up(x: int, align: int) -> int:
    """Round *x* up to the nearest multiple of *align* (must be > 0)."""
    return (x + align - 1) // align * align


def compute_struct_layout(attrs: list) -> tuple:
    """Compute (total_size, alignment) for a list of Attributes.

    Uses C-like struct layout rules:
      - Each field is placed at an offset aligned to its type alignment.
      - The total struct size is rounded up to the maximum field alignment.
    """
    offset = 0
    max_align = 1

    for attr in attrs:
        a = ALIGN_MAP[attr.type]
        if attr.type == "bytes":
            s = attr.size
        else:
            s = SIZEOF_MAP[attr.type]

        offset = align_up(offset, a)
        offset += s
        max_align = max(max_align, a)

    total_size = align_up(offset, max_align)
    return total_size, max_align


# ---------------------------------------------------------------------------
# Validation helpers (each returns an error message string or None)
# ---------------------------------------------------------------------------


def _check_top_level(data: Any) -> Optional[str]:
    """Rule: Top-level is a JSON object."""
    if not isinstance(data, dict):
        return "Config must be a JSON object"
    return None


def _check_version(data: Dict[str, Any]) -> Optional[str]:
    """Rule: version must be '1'."""
    version = data.get("version")
    if version != "1":
        return f"Unsupported config version: '{version}' (expected '1')"
    return None


def _check_name(data: Dict[str, Any]) -> Optional[str]:
    """Rule: Config must have a valid 'name' field (C identifier, 1–63 chars)."""
    name = data.get("name")
    if not isinstance(name, str) or not name:
        return "Config name must be a non-empty string"
    if len(name) > 63:
        return f"Config name is too long ({len(name)} > 63 characters)"
    if not is_valid_c_identifier(name):
        return f"Config name '{name}' is not a valid C identifier"
    return None


def _check_interfaces_array(data: Dict[str, Any]) -> Optional[str]:
    """Rule: interfaces must be a non-empty array."""
    ifaces = data.get("interfaces")
    if not isinstance(ifaces, list):
        return "interfaces must be a non-empty array"
    if len(ifaces) == 0:
        return "interfaces must be a non-empty array"
    if len(ifaces) > MAX_INTERFACES:
        return f"Number of interfaces ({len(ifaces)}) exceeds maximum ({MAX_INTERFACES})"
    return None


def _check_interface(iface_data: Any, seen_names: set) -> Optional[str]:
    """Rule: interface is object with valid name, max_records, attributes."""
    if not isinstance(iface_data, dict):
        return "Each interface must be a JSON object"

    # name
    name = iface_data.get("name")
    if not isinstance(name, str) or not name:
        return "Interface name must be a non-empty string"
    if len(name) > MAX_INTERFACE_NAME_LEN:
        return (
            f"Interface name '{name}' is too long "
            f"({len(name)} > {MAX_INTERFACE_NAME_LEN} characters)"
        )
    if not is_valid_c_identifier(name):
        return f"Interface name '{name}' is not a valid C identifier"
    if name in seen_names:
        return f"Duplicate interface name: '{name}'"
    seen_names.add(name)

    # max_records
    max_rec = iface_data.get("max_records")
    if not isinstance(max_rec, int) or isinstance(max_rec, bool):
        return f"Interface '{name}': max_records must be an integer"
    if max_rec < 1 or max_rec > MAX_RECORDS:
        return (
            f"Interface '{name}': max_records must be in [1, {MAX_RECORDS}], "
            f"got {max_rec}"
        )

    # attributes
    attrs = iface_data.get("attributes")
    if not isinstance(attrs, list):
        return f"Interface '{name}': attributes must be an array"
    if len(attrs) == 0:
        return f"Interface '{name}' has an empty attribute list"

    return None


def _check_attributes(attrs: list, iface_name: str) -> Optional[str]:
    """Check each attribute in an interface."""
    seen_attr_names: set = set()
    for attr_data in attrs:
        err = _check_attribute(attr_data, iface_name, seen_attr_names)
        if err:
            return err
    return None


def _check_attribute(attr_data: Any, iface_name: str,
                     seen_attr_names: set) -> Optional[str]:
    """Rule: attribute has valid name, type, and optional size."""
    if not isinstance(attr_data, dict):
        return f"Interface '{iface_name}': each attribute must be a JSON object"

    # name
    name = attr_data.get("name")
    if not isinstance(name, str) or not name:
        return f"Interface '{iface_name}': attribute name must be a non-empty string"
    if not is_valid_c_identifier(name):
        return (
            f"Interface '{iface_name}': "
            f"attribute name '{name}' is not a valid C identifier"
        )
    if name in seen_attr_names:
        return (
            f"Interface '{iface_name}': "
            f"duplicate attribute name '{name}'"
        )
    seen_attr_names.add(name)

    # type
    attr_type = attr_data.get("type")
    if not isinstance(attr_type, str) or not attr_type:
        return (
            f"Interface '{iface_name}', attribute '{name}': "
            f"type must be a non-empty string"
        )
    if attr_type not in SUPPORTED_TYPES:
        return (
            f"Interface '{iface_name}', attribute '{name}': "
            f"unsupported type '{attr_type}' (supported: "
            f"{', '.join(sorted(SUPPORTED_TYPES))})"
        )

    # size field
    has_size = "size" in attr_data
    size = attr_data.get("size")

    if attr_type == "bytes":
        if not has_size:
            return (
                f"Interface '{iface_name}', attribute '{name}': "
                f"bytes type requires a 'size' field"
            )
        if not isinstance(size, int) or isinstance(size, bool):
            return (
                f"Interface '{iface_name}', attribute '{name}': "
                f"size must be an integer"
            )
        if size < 1 or size > MAX_BYTES_SIZE:
            return (
                f"Interface '{iface_name}', attribute '{name}': "
                f"bytes size must be in [1, {MAX_BYTES_SIZE}], got {size}"
            )
    else:
        # Non-bytes types: warn if size is present
        if has_size:
            print(
                f"WARNING: Interface '{iface_name}', attribute '{name}': "
                f"size field is ignored for type '{attr_type}'",
                file=sys.stderr,
            )

    return None


def _check_total_records(interfaces: List[Interface]) -> Optional[str]:
    """Rule 12: sum of max_records across all interfaces must be ≤ 2^31."""
    total = sum(iface.max_records for iface in interfaces)
    if total > 2_147_483_648:
        return (
            f"Total record count ({total}) exceeds maximum "
            f"(2^31 = 2,147,483,648)"
        )
    return None


def _check_total_shm_size(interfaces: List[Interface]) -> Optional[str]:
    """
    Check that total shared memory fits within 1 GiB.

    Uses the same layout rules as the C++ code generator:
      ShmHeader (64 B) + InterfaceDesc array (128 B × N)
      + page alignment padding (up to 4096 B worst case)
      + per-interface: record_size * max_records + InterfaceMeta (64 B)

    record_size = sizeof(RecordHeader) + sizeof(UserStruct)
                  rounded up to alignof(UserStruct)

    Layout computation delegates to compute_struct_layout to stay in sync
    with lpipe_gen.py (addresses review M3).
    """
    header_size = 64        # ShmHeader
    desc_size = 128         # InterfaceDesc per interface
    meta_size = 64          # InterfaceMeta per interface
    record_header_size = 16  # RecordHeader
    page_size = 4096        # Conservative page alignment padding

    total = header_size + desc_size * len(interfaces) + page_size

    for iface in interfaces:
        struct_size, struct_align = compute_struct_layout(iface.attributes)
        record_size = align_up(record_header_size + struct_size, struct_align)
        iface_size = iface.max_records * record_size + meta_size
        total += iface_size

    one_gib = 1024 * 1024 * 1024
    if total > one_gib:
        return (
            f"Total shared memory size ({total} bytes) exceeds "
            f"1 GiB limit ({one_gib} bytes)"
        )
    return None


# ---------------------------------------------------------------------------
# Main validation entry point
# ---------------------------------------------------------------------------


def validate_config(json_path: str) -> Config:
    """
    Open, parse, and validate a lpipe JSON configuration file.

    Returns a ``Config`` dataclass instance on success.
    Exits with code 1 and prints error messages to stderr on failure.
    """
    try:
        with open(json_path, "r") as f:
            data = json.load(f)
    except OSError as e:
        print(f"ERROR: Cannot read '{json_path}': {e}", file=sys.stderr)
        sys.exit(1)
    except json.JSONDecodeError as e:
        print(f"ERROR: Invalid JSON in '{json_path}': {e}", file=sys.stderr)
        sys.exit(1)
    except UnicodeDecodeError as e:
        print(f"ERROR: Cannot decode '{json_path}' as UTF-8: {e}", file=sys.stderr)
        sys.exit(1)

    # 1. Top-level object
    err = _check_top_level(data)
    if err:
        print(f"ERROR: {err}", file=sys.stderr)
        sys.exit(1)

    # 2. Version
    err = _check_version(data)
    if err:
        print(f"ERROR: {err}", file=sys.stderr)
        sys.exit(1)

    # 2b. Name
    err = _check_name(data)
    if err:
        print(f"ERROR: {err}", file=sys.stderr)
        sys.exit(1)

    # 3. Interfaces array
    err = _check_interfaces_array(data)
    if err:
        print(f"ERROR: {err}", file=sys.stderr)
        sys.exit(1)

    # 4. Interfaces
    ifaces_data = data["interfaces"]
    seen_iface_names: set = set()
    interfaces: List[Interface] = []

    for idx, iface_data in enumerate(ifaces_data):
        err = _check_interface(iface_data, seen_iface_names)
        if err:
            print(f"ERROR: {err}", file=sys.stderr)
            sys.exit(1)

        name = iface_data["name"]
        max_rec = iface_data["max_records"]
        attrs_data = iface_data["attributes"]

        err = _check_attributes(attrs_data, name)
        if err:
            print(f"ERROR: {err}", file=sys.stderr)
            sys.exit(1)

        attributes: List[Attribute] = []
        for attr in attrs_data:
            attr_name = attr["name"]
            attr_type = attr["type"]
            attr_size = attr.get("size", 0)
            attributes.append(Attribute(name=attr_name, type=attr_type,
                                       size=attr_size))

        interfaces.append(Interface(name=name, max_records=max_rec,
                                    attributes=attributes))

    # 5. Total record count check (Rule 12: sum(max_records) ≤ 2^31)
    err = _check_total_records(interfaces)
    if err:
        print(f"ERROR: {err}", file=sys.stderr)
        sys.exit(1)

    # 6. Total SHM size check (uses already-validated Interface objects)
    err = _check_total_shm_size(interfaces)
    if err:
        print(f"ERROR: {err}", file=sys.stderr)
        sys.exit(1)

    return Config(version="1", name=data["name"], interfaces=interfaces)


# ---------------------------------------------------------------------------
# CLI entry point
# ---------------------------------------------------------------------------


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(f"Usage: python {sys.argv[0]} <config.json>", file=sys.stderr)
        sys.exit(1)

    validate_config(sys.argv[1])
    print("Validation OK")
