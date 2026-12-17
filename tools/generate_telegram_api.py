#!/usr/bin/env python3
# Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
# SPDX-License-Identifier: MIT
"""Generates compact Args structs and async functions from a small YAML schema.

Usage:
    python3 tools/generate_telegram_api.py \
        tools/telegram_api_schema.yaml \
        include/ashprenger/telegram/generated_methods.hpp

The schema is intentionally small (see tools/telegram_api_schema.yaml): every method becomes
`generated::<snake_name>(tg, <snake_name>_args, callback)` which calls api::async_call().
Only the standard library is required (no PyYAML).
"""

from __future__ import annotations

import re
import sys
from dataclasses import dataclass
from pathlib import Path


@dataclass
class Field:
    """One named parameter of a Bot API method and its C++ type."""
    name: str
    type: str
    optional: bool


@dataclass
class Method:
    """One Bot API method from the schema: its Bot API name and ordered parameters."""
    name: str
    fields: list[Field]


def snake_case(name: str) -> str:
    """Converts a Bot API method name (sendPoll) to the C++ name (send_poll)."""
    name = re.sub(r"(.)([A-Z][a-z]+)", r"\1_\2", name)
    name = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", name)
    return name.lower()


def parse_schema(text: str) -> list[Method]:
    """Parses the tiny YAML subset used by telegram_api_schema.yaml.

    Format: a "methods:" header followed by two-space indented method names and four-space inde-
    nted "field: type" lines. A trailing '?' marks an optional field. Raises ValueError on an
    unknown type or a malformed line.
    """
    methods: list[Method] = []
    current: Method | None = None
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].rstrip()
        if not line.strip() or line.strip() == "methods:":
            continue
        indent = len(line) - len(line.lstrip(" "))
        stripped = line.strip()
        if indent == 2 and stripped.endswith(":"):
            current = Method(stripped[:-1], [])
            methods.append(current)
        elif indent == 4 and ":" in stripped and current is not None:
            field_name, field_type = [part.strip() for part in stripped.split(":", 1)]
            optional = field_type.endswith("?")
            if optional:
                field_type = field_type[:-1]
            if field_type not in {"string", "int64", "int", "bool", "double", "chat_ref", "string_list", "json",
                                  "json_array"}:
                raise ValueError(f"Unknown type {field_type!r} for {current.name}.{field_name}")
            current.fields.append(Field(field_name, field_type, optional))
        else:
            raise ValueError(f"Cannot parse line: {raw!r}")
    if not methods:
        raise ValueError("No methods in schema")
    return methods


def cpp_type(field: Field) -> str:
    """Maps a schema type to the C++ member type; optional scalar fields become std::optional<T>.

    Strings, bools and string lists use an empty value / false to mean "not set", so they stay
    plain types even when marked optional.
    """
    base = {
        "string": "std::string",
        "int64": "std::int64_t",
        "int": "int",
        "bool": "bool",
        "double": "double",
        "chat_ref": "chat_ref",
        "string_list": "std::vector<std::string>",
        "json": "json::value",
        "json_array": "json::array",
    }[field.type]
    if not field.optional:
        return base
    if field.type in {"string", "string_list"}:
        return base  # empty string / empty vector mean "not set"
    if field.type in {"json", "json_array"}:
        return base
    return f"std::optional<{base}>"


def default_value(field: Field) -> str:
    """Default member initializer: value-initialized for every type."""
    return " {}"


def emit_field_set(field: Field) -> str:
    """Emits the C++ line that copies one field into the JSON request parameters."""
    name = field.name
    if not field.optional:
        if field.type == "chat_ref":
            return f'        params.set("{name}", chat_ref_value(args.{name}));'
        if field.type == "string_list":
            return f'        params.set("{name}", args.{name});'
        return f'        params.set("{name}", args.{name});'
    if field.type == "string":
        return f'        if (!args.{name}.empty()) params.set("{name}", args.{name});'
    if field.type == "bool":
        # std::optional<bool>: false is an explicit value, only std::nullopt is treated as "not set"
        return f'        if (args.{name}) params.set("{name}", *args.{name});'
    if field.type == "string_list":
        return f'        if (!args.{name}.empty()) params.set("{name}", args.{name});'
    return f'        if (args.{name}) params.set("{name}", *args.{name});'


def generate(methods: list[Method]) -> str:
    """Renders the complete header with the copyright notice, Args structs and free functions."""
    out: list[str] = []
    out.append("// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>")
    out.append("// SPDX-License-Identifier: MIT")
    out.append("//")
    out.append("// Generated by tools/generate_telegram_api.py from tools/telegram_api_schema.yaml. Do not edit.")
    out.append("// Compact Args structs and async free functions for methods without a hand-written wrapper.")
    out.append("")
    out.append("#ifndef ASHPRENGER_TELEGRAM_GENERATED_METHODS_HPP")
    out.append("#define ASHPRENGER_TELEGRAM_GENERATED_METHODS_HPP")
    out.append("")
    out.append("#include <cstdint>")
    out.append("#include <memory>")
    out.append("#include <optional>")
    out.append("#include <string>")
    out.append("#include <utility>")
    out.append("#include <vector>")
    out.append("")
    out.append("#include \"api.hpp\"")
    out.append("")
    out.append("namespace ashprenger::telegram::generated {")
    out.append("")
    for method in methods:
        snake = snake_case(method.name)
        out.append(f"    // Named arguments of generated::{snake}() for the Bot API {method.name} method")
        out.append(f"    struct {snake}_args {{")
        for field in method.fields:
            out.append(f"        {cpp_type(field)} {field.name}{default_value(field)};")
        out.append("    };")
        out.append("")
        out.append(f'    // Calls {method.name} through api::async_call(); callback receives telegram::error and the "result"')
        out.append(f"    inline void {snake}(const std::shared_ptr<api>& tg, const {snake}_args& args,")
        out.append("        api::result_cb callback = {}) {")
        out.append("        if (!tg) return;")
        out.append("        json::object params;")
        for field in method.fields:
            out.append(emit_field_set(field))
        out.append(f'        tg->async_call("{method.name}", std::move(params), std::move(callback));')
        out.append("    }")
        out.append("")
    out.append("} // namespace ashprenger::telegram::generated")
    out.append("")
    out.append("#endif //ASHPRENGER_TELEGRAM_GENERATED_METHODS_HPP")
    out.append("")
    return "\n".join(out)


def main() -> int:
    """CLI entry point: generator <schema.yaml> <output.hpp>."""
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    schema = Path(sys.argv[1]).read_text(encoding="utf-8")
    methods = parse_schema(schema)
    output = generate(methods)
    destination = Path(sys.argv[2])
    destination.parent.mkdir(parents=True, exist_ok=True)
    old = destination.read_text(encoding="utf-8") if destination.exists() else None
    if old != output:
        destination.write_text(output, encoding="utf-8")
        print(f"generated {len(methods)} methods -> {destination}")
    else:
        print(f"{destination} is up to date ({len(methods)} methods)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
