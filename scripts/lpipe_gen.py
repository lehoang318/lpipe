#!/usr/bin/env python3
"""
lpipe Code Generator

Reads a validated JSON configuration and emits C++ headers with:
- Per-interface struct definitions with static_assert size guards
- Layout header with InterfaceDef array, total SHM size, and offset constants
- Umbrella include header

Usage:
    python3 lpipe_gen.py <config.json> <output_dir>
"""

import os
import sys
import string

# ---------------------------------------------------------------------------
# Ensure we can import schema from the same directory
# ---------------------------------------------------------------------------
_SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _SCRIPT_DIR)
import schema
from schema import compute_struct_layout, align_up, SIZEOF_MAP, ALIGN_MAP

# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------

TEMPLATES_DIR = os.path.join(_SCRIPT_DIR, "..", "templates")

CPP_TYPE_MAP = {
    "uint8": "uint8_t",
    "uint32": "uint32_t",
    "int32": "int32_t",
    "float32": "float",
    "bytes": "uint8_t",
}

SIZE_SHM_HEADER = 64        # sizeof(ShmHeader)
SIZE_INTERFACE_DESC = 128   # sizeof(InterfaceDesc)
SIZE_RECORD_HEADER = 16     # sizeof(RecordHeader)
SIZE_INTERFACE_META = 64    # sizeof(InterfaceMeta)
ONE_GIB = 1024 * 1024 * 1024


# ---------------------------------------------------------------------------
# Member declaration
# ---------------------------------------------------------------------------

def generate_member_declaration(attr: schema.Attribute) -> str:
    """Generate a single C++ member declaration string from an Attribute."""
    if attr.type == "bytes":
        return f"    {CPP_TYPE_MAP[attr.type]} {attr.name}[{attr.size}];"
    else:
        return f"    {CPP_TYPE_MAP[attr.type]} {attr.name};"


# ---------------------------------------------------------------------------
# Per-interface header generation
# ---------------------------------------------------------------------------

def generate_interface_header(iface: schema.Interface,
                               output_dir: str,
                               templates_dir: str,
                               namespace: str) -> tuple:
    """Generate a per-interface C++ header. Returns (struct_size, struct_align, record_size)."""
    template_path = os.path.join(templates_dir, "interface_hpp.tmpl")
    try:
        with open(template_path, "r") as f:
            template = string.Template(f.read())
    except FileNotFoundError:
        print(f"ERROR: Template file not found: {template_path}", file=sys.stderr)
        sys.exit(1)

    struct_size, struct_align = compute_struct_layout(iface.attributes)
    record_size = align_up(SIZE_RECORD_HEADER + struct_size, struct_align)

    # Build member declarations
    member_lines = [generate_member_declaration(a) for a in iface.attributes]
    members = "\n".join(member_lines)

    content = template.substitute(
        namespace=namespace,
        struct_name=iface.name,
        members=members,
        iface_name=iface.name,
        max_records=str(iface.max_records),
        python_record_size=str(record_size),
        python_size=str(struct_size),
    )

    out_path = os.path.join(output_dir, f"lpipe_gen_{iface.name}.hpp")
    with open(out_path, "w") as f:
        f.write(content)

    print(f"  Generated {out_path}  (struct size={struct_size}, align={struct_align}, "
          f"record_size={record_size})")
    return struct_size, struct_align, record_size


# ---------------------------------------------------------------------------
# SHM layout computation
# ---------------------------------------------------------------------------

def compute_layout_offsets(config: schema.Config,
                           struct_cache: dict = None) -> tuple:
    """Compute per-interface buffer and meta offsets within the SHM region.

    Args:
        struct_cache: Optional dict mapping iface_name -> (struct_size, struct_align, record_size)
                      to avoid recomputing struct layouts.

    Returns a tuple of:
      - offsets: dict mapping iface_name -> {buffer_offset, meta_offset, record_size}
      - total_size: total shared memory size in bytes

    Layout (in order):
        1. ShmHeader                     (64 bytes)
        2. InterfaceDesc[count]          (count * 128 bytes)
        3. For each interface in order:
           a. Buffer data               (record_size * max_records, aligned to 64)
           b. InterfaceMeta              (64 bytes)
    """
    offsets = {}
    size = SIZE_SHM_HEADER
    size += len(config.interfaces) * SIZE_INTERFACE_DESC

    for iface in config.interfaces:
        # Use cached struct metadata if available to avoid recomputation
        if struct_cache and iface.name in struct_cache:
            struct_size, struct_align, record_size = struct_cache[iface.name]
        else:
            struct_size, struct_align = compute_struct_layout(iface.attributes)
            record_size = align_up(SIZE_RECORD_HEADER + struct_size, struct_align)
        buffer_bytes = align_up(record_size * iface.max_records, 64)

        buffer_offset = size
        size += buffer_bytes

        meta_offset = size
        size += SIZE_INTERFACE_META

        offsets[iface.name] = {
            "buffer_offset": buffer_offset,
            "meta_offset": meta_offset,
            "record_size": record_size,
        }

    # Sanity checks
    assert size <= ONE_GIB, (
        f"Total SHM size {size} exceeds 1 GiB limit ({ONE_GIB})"
    )
    assert size < 2**64, (
        f"Total SHM size {size} exceeds uint64_t max"
    )

    return offsets, size


# ---------------------------------------------------------------------------
# Layout header generation
# ---------------------------------------------------------------------------

def generate_layout_header(config: schema.Config,
                            output_dir: str,
                            templates_dir: str,
                            namespace: str,
                            shm_name: str,
                            config_name: str,
                            struct_cache: dict = None) -> None:
    """Generate the layout header with InterfaceDef array, offsets, and total size.

    Args:
        struct_cache: Optional dict mapping iface_name -> (struct_size, struct_align, record_size)
                      to avoid recomputing struct layouts.
    """
    template_path = os.path.join(templates_dir, "layout_hpp.tmpl")
    try:
        with open(template_path, "r") as f:
            template = string.Template(f.read())
    except FileNotFoundError:
        print(f"ERROR: Template file not found: {template_path}", file=sys.stderr)
        sys.exit(1)

    offsets, total_size = compute_layout_offsets(config, struct_cache)

    # Interface includes (one per interface)
    inc_lines = []
    for iface in config.interfaces:
        inc_lines.append(f'#include "lpipe_gen_{iface.name}.hpp"')
    interface_includes = "\n".join(inc_lines)

    # InterfaceDef list using kInterfaceDef_ constants from per-interface headers
    def_entries = [f"    kInterfaceDef_{iface.name}" for iface in config.interfaces]
    def_list = ",\n".join(def_entries)

    # Offset constants
    offset_lines = []
    for iface in config.interfaces:
        off = offsets[iface.name]
        offset_lines.append(
            f'constexpr uint64_t kOffset_{iface.name}_buffer = {off["buffer_offset"]};'
        )
        offset_lines.append(
            f'constexpr uint64_t kOffset_{iface.name}_meta   = {off["meta_offset"]};'
        )
        offset_lines.append(
            f'constexpr uint32_t kRecordSize_{iface.name} = {off["record_size"]};'
        )
    offset_constants = "\n".join(offset_lines)

    content = template.substitute(
        namespace=namespace,
        shm_name=shm_name,
        interface_includes=interface_includes,
        iface_count=str(len(config.interfaces)),
        def_list=def_list,
        total_size=str(total_size),
        offset_constants=offset_constants,
    )

    out_path = os.path.join(output_dir, f"lpipe_gen_{config_name}_layout.hpp")
    with open(out_path, "w") as f:
        f.write(content)

    print(f"  Generated {out_path}  (total SHM size={total_size})")


# ---------------------------------------------------------------------------
# All-in-one header generation
# ---------------------------------------------------------------------------

def generate_all_header(config: schema.Config,
                         output_dir: str,
                         templates_dir: str,
                         namespace: str,
                         config_name: str) -> None:
    """Generate the umbrella include header."""
    template_path = os.path.join(templates_dir, "all_hpp.tmpl")
    try:
        with open(template_path, "r") as f:
            template = string.Template(f.read())
    except FileNotFoundError:
        print(f"ERROR: Template file not found: {template_path}", file=sys.stderr)
        sys.exit(1)

    # Include list: per-interface headers + config-specific layout header
    inc_lines = []
    for iface in config.interfaces:
        inc_lines.append(f'#include "lpipe_gen_{iface.name}.hpp"')
    inc_lines.append(f'#include "lpipe_gen_{config_name}_layout.hpp"')
    include_list = "\n".join(inc_lines)

    content = template.substitute(include_list=include_list)

    out_path = os.path.join(output_dir, f"lpipe_gen_{config_name}_all.hpp")
    with open(out_path, "w") as f:
        f.write(content)

    print(f"  Generated {out_path}")


# ---------------------------------------------------------------------------
# CLI entry point
# ---------------------------------------------------------------------------

def main() -> None:
    if len(sys.argv) != 3:
        print(f"Usage: python {sys.argv[0]} <config.json> <output_dir>", file=sys.stderr)
        sys.exit(1)

    config_path = sys.argv[1]
    output_dir = sys.argv[2]

    # Validate config
    print(f"Loading config from: {config_path}")
    config = schema.validate_config(config_path)
    print(f"  Validated: {len(config.interfaces)} interface(s)")

    # Create output directory
    os.makedirs(output_dir, exist_ok=True)

    # Resolve templates directory (relative to this script, then up to project root)
    templates_dir = TEMPLATES_DIR
    if not os.path.isdir(templates_dir):
        print(f"ERROR: Templates directory not found: {templates_dir}", file=sys.stderr)
        sys.exit(1)

    # Compute namespace and SHM name from config name
    namespace = f"lpipe_gen_{config.name}"
    shm_name = f"/lpipe_{config.name}"
    config_name = config.name

    # Generate per-interface headers, caching struct metadata
    print(f"Generating per-interface headers...")
    struct_cache = {}
    for iface in config.interfaces:
        struct_size, struct_align, record_size = generate_interface_header(
            iface, output_dir, templates_dir, namespace)
        struct_cache[iface.name] = (struct_size, struct_align, record_size)

    # Generate layout header (pass cache to avoid recomputation)
    print(f"Generating layout header...")
    generate_layout_header(config, output_dir, templates_dir,
                           namespace, shm_name, config_name, struct_cache)

    # Generate all-in-one header
    print(f"Generating all-in-one header...")
    generate_all_header(config, output_dir, templates_dir,
                        namespace, config_name)

    # Summary
    n_ifaces = len(config.interfaces)
    print(f"\nDone. Generated {n_ifaces} interface header(s) + layout + all.")
    print(f"Output directory: {output_dir}")


if __name__ == "__main__":
    main()
