#!/usr/bin/env python3
"""
lpipe Code Generator

Reads a validated JSON configuration and emits C++ headers with:
- Per-attribute struct definitions with static_assert size guards
- Layout header with AttributeDef array, total SHM size, and offset constants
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
SIZE_ATTRIBUTE_DESC = 128   # sizeof(AttributeDesc)
SIZE_RECORD_HEADER = 16     # sizeof(RecordHeader)
SIZE_ATTRIBUTE_META = 64    # sizeof(AttributeMeta)
ONE_GIB = 1024 * 1024 * 1024


# ---------------------------------------------------------------------------
# Member declaration
# ---------------------------------------------------------------------------

def generate_member_declaration(fld: schema.Field) -> str:
    """Generate a single C++ member declaration string from a Field."""
    if fld.type == "bytes":
        return f"    {CPP_TYPE_MAP[fld.type]} {fld.name}[{fld.size}];"
    else:
        return f"    {CPP_TYPE_MAP[fld.type]} {fld.name};"


# ---------------------------------------------------------------------------
# Per-attribute header generation
# ---------------------------------------------------------------------------

def generate_attribute_header(attr: schema.Attribute,
                               output_dir: str,
                               templates_dir: str,
                               namespace: str) -> tuple:
    """Generate a per-attribute C++ header. Returns (struct_size, struct_align, record_size)."""
    template_path = os.path.join(templates_dir, "attribute_hpp.tmpl")
    try:
        with open(template_path, "r") as f:
            template = string.Template(f.read())
    except FileNotFoundError:
        print(f"ERROR: Template file not found: {template_path}", file=sys.stderr)
        sys.exit(1)

    struct_size, struct_align = compute_struct_layout(attr.fields)
    record_size = align_up(SIZE_RECORD_HEADER + struct_size, struct_align)

    # Build member declarations
    member_lines = [generate_member_declaration(f) for f in attr.fields]
    members = "\n".join(member_lines)

    content = template.substitute(
        namespace=namespace,
        struct_name=attr.name,
        members=members,
        attr_name=attr.name,
        max_records=str(attr.max_records),
        python_record_size=str(record_size),
        python_size=str(struct_size),
    )

    out_path = os.path.join(output_dir, f"lpipe_gen_{attr.name}.hpp")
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
    """Compute per-attribute buffer and meta offsets within the SHM region.

    Args:
        struct_cache: Optional dict mapping attr_name -> (struct_size, struct_align, record_size)
                      to avoid recomputing struct layouts.

    Returns a tuple of:
      - offsets: dict mapping attr_name -> {buffer_offset, meta_offset, record_size}
      - total_size: total shared memory size in bytes

    Layout (in order):
        1. ShmHeader                     (64 bytes)
        2. AttributeDesc[count]          (count * 128 bytes)
        3. For each attribute in order:
           a. Buffer data               (record_size * max_records, aligned to 64)
           b. AttributeMeta              (64 bytes)
    """
    offsets = {}
    size = SIZE_SHM_HEADER
    size += len(config.attributes) * SIZE_ATTRIBUTE_DESC

    for attr in config.attributes:
        # Use cached struct metadata if available to avoid recomputation
        if struct_cache and attr.name in struct_cache:
            struct_size, struct_align, record_size = struct_cache[attr.name]
        else:
            struct_size, struct_align = compute_struct_layout(attr.fields)
            record_size = align_up(SIZE_RECORD_HEADER + struct_size, struct_align)
        buffer_bytes = align_up(record_size * attr.max_records, 64)

        buffer_offset = size
        size += buffer_bytes

        meta_offset = size
        size += SIZE_ATTRIBUTE_META

        offsets[attr.name] = {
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
    """Generate the layout header with AttributeDef array, offsets, and total size.

    Args:
        struct_cache: Optional dict mapping attr_name -> (struct_size, struct_align, record_size)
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

    # Attribute includes (one per attribute)
    inc_lines = []
    for attr in config.attributes:
        inc_lines.append(f'#include "lpipe_gen_{attr.name}.hpp"')
    attribute_includes = "\n".join(inc_lines)

    # AttributeDef list using kAttributeDef_ constants from per-attribute headers
    attr_def_entries = [f"    kAttributeDef_{attr.name}" for attr in config.attributes]
    attr_def_list = ",\n".join(attr_def_entries)

    # Offset constants
    offset_lines = []
    for attr in config.attributes:
        off = offsets[attr.name]
        offset_lines.append(
            f'constexpr uint64_t kOffset_{attr.name}_buffer = {off["buffer_offset"]};'
        )
        offset_lines.append(
            f'constexpr uint64_t kOffset_{attr.name}_meta   = {off["meta_offset"]};'
        )
        offset_lines.append(
            f'constexpr uint32_t kRecordSize_{attr.name} = {off["record_size"]};'
        )
    offset_constants = "\n".join(offset_lines)

    content = template.substitute(
        namespace=namespace,
        shm_name=shm_name,
        attribute_includes=attribute_includes,
        attr_count=str(len(config.attributes)),
        attr_def_list=attr_def_list,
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

    # Include list: per-attribute headers + config-specific layout header
    inc_lines = []
    for attr in config.attributes:
        inc_lines.append(f'#include "lpipe_gen_{attr.name}.hpp"')
    inc_lines.append(f'#include "lpipe_gen_{config_name}_layout.hpp"')
    include_list = "\n".join(inc_lines)

    content = template.substitute(include_list=include_list,
                                   config_name=config_name)

    out_path = os.path.join(output_dir, f"lpipe_gen_{config_name}_all.hpp")
    with open(out_path, "w") as f:
        f.write(content)

    print(f"  Generated {out_path}")


def generate_typed_header(config: schema.Config,
                           output_dir: str,
                           templates_dir: str,
                           namespace: str,
                           config_name: str) -> None:
    """Generate the typed wrapper header with TypedProvider and TypedConsumer."""
    template_path = os.path.join(templates_dir, "typed_hpp.tmpl")
    try:
        with open(template_path, "r") as f:
            template = string.Template(f.read())
    except FileNotFoundError:
        print(f"ERROR: Template file not found: {template_path}", file=sys.stderr)
        sys.exit(1)

    # Attribute includes
    inc_lines = []
    for attr in config.attributes:
        inc_lines.append(f'#include "lpipe_gen_{attr.name}.hpp"')
    attribute_includes = "\n".join(inc_lines)

    # Provider write methods: one const-ref + one rvalue per attribute
    provider_write_methods = []
    provider_read_methods = []
    consumer_read_methods = []
    provider_read_ptr_methods = []
    consumer_read_ptr_methods = []

    for i, attr in enumerate(config.attributes):
        an = attr.name  # attribute name

        # Provider write (const ref)
        provider_write_methods.append(
            f'    lpipe::Error write_{an}(const {an}& data) '
            f'{{ return provider_->write({i}, data); }}'
        )
        # Provider write (rvalue)
        provider_write_methods.append(
            f'    lpipe::Error write_{an}({an}&& data) '
            f'{{ return provider_->write({i}, std::move(data)); }}'
        )
        # Provider read
        provider_read_methods.append(
            f'    lpipe::Error read_{an}({an}& data, '
            f'uint64_t* out_ts = nullptr, uint8_t* out_counter = nullptr) '
            f'{{ return provider_->read({i}, data, out_ts, out_counter); }}'
        )
        # Consumer read
        consumer_read_methods.append(
            f'    lpipe::Error read_{an}({an}& data, '
            f'uint64_t* out_ts = nullptr, uint8_t* out_counter = nullptr) '
            f'{{ return consumer_->read({i}, data, out_ts, out_counter); }}'
        )
        # Provider read_ptr
        provider_read_ptr_methods.append(
            f'    std::unique_ptr<{an}> read_{an}_ptr('
            f'uint64_t* out_ts = nullptr, uint8_t* out_counter = nullptr) '
            f'{{ return provider_->read_ptr<{an}>({i}, out_ts, out_counter); }}'
        )
        # Provider read_ptr with error
        provider_read_ptr_methods.append(
            f'    std::unique_ptr<{an}> read_{an}_ptr('
            f'lpipe::Error& out_err, '
            f'uint64_t* out_ts = nullptr, uint8_t* out_counter = nullptr) '
            f'{{ return provider_->read_ptr<{an}>({i}, &out_err, out_ts, out_counter); }}'
        )
        # Consumer read_ptr
        consumer_read_ptr_methods.append(
            f'    std::unique_ptr<{an}> read_{an}_ptr('
            f'uint64_t* out_ts = nullptr, uint8_t* out_counter = nullptr) '
            f'{{ return consumer_->read_ptr<{an}>({i}, out_ts, out_counter); }}'
        )
        # Consumer read_ptr with error
        consumer_read_ptr_methods.append(
            f'    std::unique_ptr<{an}> read_{an}_ptr('
            f'lpipe::Error& out_err, '
            f'uint64_t* out_ts = nullptr, uint8_t* out_counter = nullptr) '
            f'{{ return consumer_->read_ptr<{an}>({i}, &out_err, out_ts, out_counter); }}'
        )

    content = template.substitute(
        namespace=namespace,
        attribute_includes=attribute_includes,
        layout_include=f'lpipe_gen_{config_name}_layout.hpp',
        provider_write_methods="\n".join(provider_write_methods),
        provider_read_methods="\n".join(provider_read_methods),
        consumer_read_methods="\n".join(consumer_read_methods),
        provider_read_ptr_methods="\n".join(provider_read_ptr_methods),
        consumer_read_ptr_methods="\n".join(consumer_read_ptr_methods),
    )

    out_path = os.path.join(output_dir, f"lpipe_gen_{config_name}_typed.hpp")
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
    print(f"  Validated: {len(config.attributes)} attribute(s)")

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

    # Generate per-attribute headers, caching struct metadata
    print(f"Generating per-attribute headers...")
    struct_cache = {}
    for attr in config.attributes:
        struct_size, struct_align, record_size = generate_attribute_header(
            attr, output_dir, templates_dir, namespace)
        struct_cache[attr.name] = (struct_size, struct_align, record_size)

    # Generate layout header (pass cache to avoid recomputation)
    print(f"Generating layout header...")
    generate_layout_header(config, output_dir, templates_dir,
                           namespace, shm_name, config_name, struct_cache)

    # Generate all-in-one header
    print(f"Generating all-in-one header...")
    generate_all_header(config, output_dir, templates_dir,
                        namespace, config_name)

    # Generate typed wrapper header
    print(f"Generating typed wrapper header...")
    generate_typed_header(config, output_dir, templates_dir,
                          namespace, config_name)

    # Summary
    n_attrs = len(config.attributes)
    print(f"\nDone. Generated {n_attrs} attribute header(s) + layout + all + typed.")
    print(f"Output directory: {output_dir}")


if __name__ == "__main__":
    main()
