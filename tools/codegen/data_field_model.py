"""Bounded, domain-independent Data field expansion shared by both generators.

Paths are C++ member/index expressions and stable editor/archive identities.
Records are inspected by Clang, not inferred from a domain-specific type name.
"""
from dataclasses import dataclass
import re
from generate_resource_data import TypeSpec, clang_ast, parse_fields, split_template_arguments


SCALAR_KINDS = {
    "int": "Int32", "unsigned int": "Unsigned32",
    "unsigned long": "Unsigned64", "unsigned long long": "Unsigned64",
    "bool": "Boolean", "float": "Float32",
    "float[3]": "Float3", "std::string": "Text",
    "std::basic_string<char>": "Text",
}


@dataclass
class Leaf:
    name: str
    cpp_type: str
    kind: str
    editable: bool
    transient: bool
    # std::array has no portable offsetof subscript expression. Script access
    # is typed; the current POD component codec intentionally rejects it.
    typed_index: bool = False


def under(path, parent):
    return path == parent or path.startswith(parent + ".") or path.startswith(parent + "[")


def expand_fields(compiler, root, includes, header, cpp_type, *, readonly=(),
                  transient=(), adapters=None, limit=64, definitions=()):
    policies = {"readonly": readonly, "transient": transient}
    for label, values in policies.items():
        if not isinstance(values, (list, tuple)) or any(not isinstance(v, str) or not v for v in values) or len(set(values)) != len(values):
            raise ValueError(f"Invalid {label} field list")
    adapters = adapters or (lambda _: None)
    known, leaves, records = set(), [], {}

    def record(name):
        if name not in records:
            spec = TypeSpec(header, name, name, 1, set(), None, None, [])
            records[name] = parse_fields(clang_ast(compiler, root, includes, header, name, definitions), spec)
        return records[name]

    def visit(path, name, depth, stack, typed_index=False):
        if depth > 8:
            raise ValueError(f"Data nesting exceeds 8 levels: {path}")
        known.add(path)
        if "*" in name or "&" in name or name.startswith(("const ", "volatile ")):
            raise ValueError(f"unsupported field type {name} at {path}")
        kind = adapters(name) or SCALAR_KINDS.get(name)
        if kind:
            if len(leaves) >= limit:
                raise ValueError(f"Data exceeds {limit} leaf fields")
            leaves.append(Leaf(path, name, kind,
                not any(under(path, p) for p in readonly),
                any(under(path, p) for p in transient), typed_index))
            return
        array = re.fullmatch(r"(.+?)\[(\d+)\](.*)", name)
        parsed = split_template_arguments(name)
        if array or (parsed and parsed[0] == "std::array" and len(parsed[1]) == 2):
            if array:
                element, count = array[1] + array[3], int(array[2])
            else:
                element, count_text = parsed[1]
                if not count_text.isdecimal():
                    raise ValueError(f"Array extent must resolve to a number: {path}")
                count, typed_index = int(count_text), True
            if not 1 <= count <= 64:
                raise ValueError(f"Array extent must be 1..64: {path}")
            for index in range(count):
                visit(f"{path}[{index}]", element, depth + 1, stack, typed_index)
            return
        if name.startswith("std::") or parsed or name in stack:
            raise ValueError(f"unsupported field type {name} at {path}; use a bounded Data record")
        children = record(name)
        if not children:
            raise ValueError(f"Empty Data record at {path}")
        for child in children:
            visit(path + "." + child.name, child.cpp_type, depth + 1, (*stack, name), typed_index)

    for field in record(cpp_type):
        visit(field.name, field.cpp_type, 0, (cpp_type,))
    for label, values in policies.items():
        unknown = set(values) - known
        if unknown:
            raise ValueError(f"Unknown {label} fields: {', '.join(sorted(unknown))}")
    return leaves
