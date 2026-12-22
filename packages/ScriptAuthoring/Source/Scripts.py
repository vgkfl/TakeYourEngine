"""Script declarations and field interpretation belong to this adapter."""
import json
import re
from types import SimpleNamespace

from generate_resource_data import clang_ast
from generate_script_data import generate, generate_ids
from tagged_declarations import QUOTED, preprocess, declarations


def discover(context):
    definitions = ["TYE_ECS_SCRIPT(T,S,V,...)=TYE_FOUND_SCRIPT(__FILE__,#T,S,V __VA_OPT__(,) __VA_ARGS__)"]
    definitions += [f"TYE_ECS_SCRIPT_{tag}(T,...)=TYE_FOUND_{tag}(#T,__VA_ARGS__)" for tag in ("READONLY", "TRANSIENT")]
    texts, allowed, includes = preprocess(context, definitions)
    rows = declarations(texts, "TYE_FOUND_SCRIPT", allowed, context["project_root"])
    for policy in ("readonly", "transient"):
        pattern = re.compile(r"TYE_FOUND_" + policy.upper() + r'\(\s*(' + QUOTED + r')\s*,([^)]*)\)')
        for text in texts:
            for match in pattern.finditer(text):
                name, fields = json.loads(match.group(1)), json.loads("[" + match.group(2) + "]")
                if name not in rows or (policy in rows[name] and rows[name][policy] != fields):
                    raise ValueError("Conflicting script field policy: " + name)
                rows[name][policy] = fields
    for row in rows.values():
        node = clang_ast(context["compiler"], context["project_root"], includes,
            str(context["project_root"] / row["header"]), row["cppType"], context.get("defines", ()))
        data = [child for child in node.get("inner", []) if child.get("kind") == "FieldDecl" and child.get("name") == "Data"]
        if len(data) != 1:
            raise ValueError("A script declaration needs one Data member")
        row["dataType"] = data[0]["type"].get("desugaredQualType", data[0]["type"]["qualType"])
        row["sourcePrefix"] = ""
    options = SimpleNamespace(declarations=list(rows.values()), owner_root=context["project_root"],
        source_root=context["project_root"], compiler=context["compiler"], include_directory=includes,
        definitions=context.get("defines", ()))
    return dict(files={"ProjectScripts.generated.hpp": generate(options),
        "ProjectScriptIds.generated.hpp": generate_ids(options)},
        roles=["runtime", "editor"], definitions=["TYE_PROJECT_DISCOVERY_SCRIPTS=1"],
        identities=[dict(kind="script", id=row["stableName"]) for row in rows.values()])
