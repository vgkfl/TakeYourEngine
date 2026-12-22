"""ECS authoring semantics belong to this adapter package."""
import hashlib
import json
from pathlib import Path
import re

from generate_component_data import load_declarations, locked_rows, emit, emit_traits
from tagged_declarations import QUOTED, preprocess, declarations
from Contributions import inspect as inspect_contributions,emit as emit_contributions


def discover(context):
    kinds = {"COMPONENT": "data", "MARKER": "marker", "TAG": "tag", "LAYER": "layer"}
    definitions = [f"TYE_ECS_{tag}(T,S,V,...)=TYE_FOUND_{tag}(__FILE__,#T,S,V __VA_OPT__(,) __VA_ARGS__)" for tag in kinds]
    definitions += [f"TYE_ECS_COMPONENT_{tag}(T,...)=TYE_FOUND_{tag}(#T,__VA_ARGS__)" for tag in ("READONLY", "TRANSIENT")]
    definitions += ['TYE_ECS_COMPONENT_CATALOG(T,D)=TYE_FOUND_CATALOG(__FILE__,#T,#D)']
    texts, allowed, includes = preprocess(context, definitions)
    rows = {}
    for tag, kind in kinds.items():
        for name, row in declarations(texts, "TYE_FOUND_" + tag, allowed, context["project_root"]).items():
            if name in rows:
                raise ValueError("Conflicting component kind: " + name)
            rows[name] = dict(row, kind=kind)
    for policy in ("readonly", "transient"):
        seen = {}
        pattern = re.compile(r"TYE_FOUND_" + policy.upper() + r'\(\s*(' + QUOTED + r')\s*,([^)]*)\)')
        for text in texts:
            for match in pattern.finditer(text):
                name = json.loads(match.group(1))
                fields = json.loads("[" + match.group(2) + "]")
                if name not in rows or (name in seen and seen[name] != fields):
                    raise ValueError("Conflicting component field policy: " + name)
                seen[name] = fields
                rows[name][policy] = fields
    values = load_declarations(list(rows.values()), context["project_root"], context["compiler"], context["project_root"], includes,
        context.get("defines", ()))
    lock_relative = Path(context["rule"].get("options", {}).get("schemaLock", ".tye/Schemas/Components.{scope}.schema.lock.json").format(scope=context["scope"]))
    if lock_relative.is_absolute() or ".." in lock_relative.parts or lock_relative.parts[:2] != (".tye", "Schemas"):
        raise ValueError("Component schemaLock must be inside .tye/Schemas")
    lock_path = context["project_root"] / lock_relative
    original = lock_path.read_bytes() if lock_path.exists() else None
    old = json.loads(original) if original else {}
    lock = locked_rows(values, old, context["accept_schema"])
    catalogs,snapshot=inspect_contributions(context,texts,allowed,includes)
    history=old.get('contributions',{})
    for key,record in snapshot.items():
        if key not in history and not context['accept_schema']:raise ValueError('Component contribution is not locked; explicitly accept its initial contract: '+key)
        if key in history and history[key]!=record:raise ValueError('Published component contribution changed; a schema migration is required: '+key)
    if history or snapshot:lock['contributions']={**history,**snapshot}
    edits = []
    if context["accept_schema"] and lock != old:
        edits = [dict(path=lock_relative.as_posix(), expected=hashlib.sha256(original).hexdigest() if original else None,
            content=json.dumps(lock, indent=2) + "\n")]
    return dict(files={"PackageComponents.generated.hpp":emit_contributions(catalogs),"ProjectComponents.generated.hpp": emit(values, lock),
        "ProjectComponentTraits.generated.hpp": emit_traits(values)},
        roles=["runtime", "editor", "ecs"], definitions=["TYE_PROJECT_DISCOVERY_COMPONENTS=1"],
        identities=[dict(kind="component", id=row["stableName"]) for row in values], edits=edits)
