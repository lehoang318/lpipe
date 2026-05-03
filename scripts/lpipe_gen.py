#!/usr/bin/env python3
"""
lpipe C++ header code generator.

Reads a validated JSON configuration and generates C++ headers
with typed structs and interface metadata.
"""

import argparse
import json
import os
import sys
import string

# Import validate from the same directory
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import validate


TYPE_MAP = {
    "uint8": "uint8_t",
    "uint32": "uint32_t",
    "int32": "int32_t",
    "float32": "float",
    "bytes": "uint8_t",
}


def to_pascal_case(snake: str) -> str:
    """Convert snake_case to PascalCase."""
    return "".join(word.capitalize() for word in snake.split("_"))


def to_screaming_snake_case(snake: str) -> str:
    """Convert snake_case to SCREAMING_SNAKE_CASE."""
    return snake.upper()


def render_field_declaration(field) -> str:
    """Render a single C++ member declaration from a field dict."""
    field_name = field["name"]
    field_type = field["type"]
    if field_type == "bytes":
        size = field["size"]
        return f"    uint8_t {field_name}[{size}];"
    else:
        cpp_type = TYPE_MAP[field_type]
        return f"    {cpp_type} {field_name};"


def generate(config_path: str, output_dir: str) -> None:
    """Generate C++ headers from validated JSON config."""
    # Validate and load config
    validate.validate_config(config_path)

    with open(config_path, "r") as f:
        config = json.load(f)

    interfaces = config["interfaces"]

    # Ensure output directory exists
    os.makedirs(output_dir, exist_ok=True)

    # Read template
    template_path = os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", "templates", "interface.hpp.in"
    )
    with open(template_path, "r") as f:
        template_src = f.read()
    template = string.Template(template_src)

    per_interface_files = []

    for iface in interfaces:
        name = iface["name"]
        struct_name = to_pascal_case(name)
        const_name = to_screaming_snake_case(name)
        max_records = iface["max_records"]
        fields = iface["fields"]

        # Render field declarations
        field_declarations = "\n".join(
            render_field_declaration(f) for f in fields
        )

        # Substitute template
        output = template.substitute(
            struct_name=struct_name,
            field_declarations=field_declarations,
            const_name=const_name,
            interface_name=name,
            max_records=max_records,
        )

        # Write per-interface header
        out_filename = f"lpipe_gen_{name}.hpp"
        out_path = os.path.join(output_dir, out_filename)
        with open(out_path, "w") as f:
            f.write(output)
        per_interface_files.append((name, out_filename))

    # Generate master include file
    all_lines = ["#pragma once"]
    for name, _ in per_interface_files:
        all_lines.append(f'#include "lpipe_gen_{name}.hpp"')
    all_lines.append('#include "lpipe_gen_layout.hpp"')
    all_lines.append("")

    all_path = os.path.join(output_dir, "lpipe_gen_all.hpp")
    with open(all_path, "w") as f:
        f.write("\n".join(all_lines))

    # Generate layout metadata file
    includes_lines = []
    for name, _ in per_interface_files:
        includes_lines.append(f'#include "lpipe_gen_{name}.hpp"')

    def_entries = []
    for name, _ in per_interface_files:
        const_name = to_screaming_snake_case(name)
        def_entries.append(f"    lpipe_gen::kInterface_{const_name},")

    layout_src = f"""#pragma once
#include <cstddef>
#include "lpipe/common.hpp"
{chr(10).join(includes_lines)}

namespace lpipe_gen {{
inline constexpr size_t kNumInterfaces = {len(per_interface_files)};
inline constexpr lpipe::InterfaceDef kInterfaces[kNumInterfaces] = {{
{chr(10).join(def_entries)}
}};
}} // namespace lpipe_gen
"""

    layout_path = os.path.join(output_dir, "lpipe_gen_layout.hpp")
    with open(layout_path, "w") as f:
        f.write(layout_src)


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate lpipe C++ headers from JSON config")
    parser.add_argument("-i", "--input", required=True, help="Path to validated JSON config")
    parser.add_argument("-o", "--output", required=True, help="Output directory for generated headers")
    args = parser.parse_args()

    try:
        generate(args.input, args.output)
        return 0
    except (ValueError, FileNotFoundError, json.JSONDecodeError, OSError) as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
