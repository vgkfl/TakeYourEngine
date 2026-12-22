#!/usr/bin/env python3
"""Run authoring rules discovered in selected project/package source trees.

Rules and processors belong to adapter packages. This runner has no component,
script or System catalog and performs no runtime registration.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import sys
import tempfile
from stage_local_transaction import digest, recover, regular, stage_files, staging_lock


SCOPES = {"runtime": {"runtime"}, "editor": {"runtime", "editor"}, "test": {"runtime", "test"}}


def load_json(path):
    if path.stat().st_size > 16 * 1024 * 1024:
        raise ValueError(f"Discovery JSON is too large: {path}")
    return json.loads(path.read_text(encoding="utf-8"))


def within(path, root):
    resolved = path.resolve(strict=True)
    if path.is_symlink() or not resolved.is_relative_to(root):
        raise ValueError(f"Discovery input escapes its owner: {path}")
    return resolved


def generated_files(descriptor, generation):
    files = set()
    for rule in descriptor["rules"]:
        identity = rule["id"]
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}", identity):
            raise ValueError("Invalid discovery output owner")
        for name in rule["files"]:
            relative = Path(name)
            if relative.is_absolute() or not relative.parts or ".." in relative.parts:
                raise ValueError("Invalid discovery output path")
            files.add(generation / identity / relative)
    return files


def run(plan_path, output, compiler, includes, scope="runtime", accept_schema=False,
        defines=(), build_view=None):
    plan = load_json(Path(plan_path))
    if plan.get("schemaVersion") != 1 or scope not in SCOPES:
        raise ValueError("Unsupported source plan or compilation scope")
    project = Path(plan["projectRoot"]).resolve(strict=True)
    shared = (Path(plan["sharedModules"]).resolve(strict=True)
              if "sharedModules" in plan else None)

    def registered_input(path):
        if shared is not None and path.is_relative_to(shared):
            return within(path, shared)
        return within(path, project)

    def reference(path):
        path = registered_input(path)
        if shared is not None and path.is_relative_to(shared):
            return "shared:" + path.relative_to(shared).as_posix()
        return path.relative_to(project).as_posix()

    owners = {}
    for owner in plan["owners"]:
        if owner["id"] in owners:
            raise ValueError("Duplicate source owner")
        root = Path(owner["root"]).resolve(strict=True)
        within(Path(owner["sourceRoot"]), root)
        owners[owner["id"]] = {**owner, "root": root}
    files, seen = [], set()
    for entry in plan["files"]:
        if entry["owner"] not in owners or entry["scope"] not in SCOPES:
            raise ValueError("Unknown discovery source owner/scope")
        path = within(Path(entry["path"]), owners[entry["owner"]]["root"])
        if path in seen:
            raise ValueError("Repeated discovery input")
        seen.add(path)
        if entry["scope"] in SCOPES[scope]:
            files.append({**entry, "path": path})
    if sorted(plan["rules"]) != sorted(str(f["path"]) for f in plan["files"] if f["kind"] == "rule"):
        raise ValueError("Rule discovery does not match the selected source inventory")
    rules, rule_ids, labels = [], set(), set()
    fingerprint = hashlib.sha256()
    fingerprint.update(json.dumps([plan, compiler, list(includes), scope, list(defines)], sort_keys=True).encode())
    input_digests = {}
    for entry in files:
        path = entry["path"]
        if path.stat().st_size > 16 * 1024 * 1024 and entry["kind"] in ("header", "source", "rule"):
            raise ValueError(f"Discovery source is too large: {path}")
        if entry["kind"] in ("header", "source", "rule"):
            contents = path.read_bytes()
            fingerprint.update(str(path).encode() + b"\0" + contents)
            input_digests[path] = hashlib.sha256(contents).hexdigest()
        if entry["kind"] != "rule":
            continue
        rule = load_json(path)
        if set(rule) - {"schemaVersion", "id", "version", "tags", "extensions", "processor", "scopes", "options", "after"}:
            raise ValueError(f"Unknown discovery rule field: {path}")
        identity = rule.get("id", "")
        tags = rule.get("tags")
        if rule.get("schemaVersion") != 1 or type(rule.get("version")) is not int or rule["version"] < 1 or \
                not isinstance(identity, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}", identity) or \
                not isinstance(tags, list) or not tags or len(tags) > 32 or \
                any(not isinstance(t, str) or not re.fullmatch(r"[A-Za-z_]\w*", t) for t in tags):
            raise ValueError(f"Invalid discovery rule identity/tags: {path}")
        if identity in rule_ids:
            raise ValueError(f"Duplicate discovery rule id: {identity}")
        rule_ids.add(identity)
        selected_scopes = rule.get("scopes", ["runtime", "editor", "test"])
        if not isinstance(selected_scopes, list) or any(s not in SCOPES for s in selected_scopes):
            raise ValueError("Invalid rule scopes")
        if scope not in selected_scopes:
            continue
        for tag in tags:
            if tag in labels:
                raise ValueError(f"Ambiguous discovery tag: {tag}")
            labels.add(tag)
        relative = rule.get("processor")
        if not isinstance(relative, str) or Path(relative).is_absolute() or not relative:
            raise ValueError("A rule needs an owner-relative processor path")
        processor = within(path.parent / relative, owners[entry["owner"]]["root"])
        if not processor.is_file() or processor.suffix != ".py" or processor not in {f["path"] for f in files}:
            raise ValueError("A rule processor must be a Python authoring file")
        fingerprint.update(str(processor).encode() + processor.read_bytes())
        input_digests[processor] = digest(processor)
        extensions = rule.get("extensions", [".h", ".hpp"])
        if not isinstance(extensions, list) or not extensions or any(not isinstance(e, str) or not re.fullmatch(r"\.[A-Za-z0-9]+", e) for e in extensions):
            raise ValueError("Invalid discovery extensions")
        if not isinstance(rule.get("options", {}), dict):
            raise ValueError("Rule options must be an object")
        pattern = re.compile(r"\b(?:" + "|".join(map(re.escape, tags)) + r")\s*\(")
        candidates = [f for f in files if f["path"].suffix in extensions and pattern.search(f["path"].read_text(encoding="utf-8"))]
        rules.append((identity, rule, entry, processor, candidates))
    pending, ordered = {item[0]: item for item in rules}, []
    active_rule_ids = set(pending)
    while pending:
        ready = []
        for identity, item in sorted(pending.items()):
            after = item[1].get("after", [])
            if not isinstance(after, list) or any(not isinstance(dependency, str) or dependency not in active_rule_ids for dependency in after):
                raise ValueError(f"Unavailable rule dependency: {identity}")
            if not any(dependency in pending for dependency in after):
                ready.append(identity)
        if not ready:
            raise ValueError("Discovery rule dependency cycle")
        for identity in ready:
            ordered.append(pending.pop(identity))
    output = Path(output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    active = output / "active.json"
    build_view = (Path(build_view).absolute() if build_view is not None else
                  output / f"configured-{scope}.json")
    if not re.fullmatch(rf"configured-{scope}\.json", build_view.name) or ".." in build_view.parts:
        raise ValueError("Invalid build-local discovery descriptor path")
    build_view = build_view.parent.resolve() / build_view.name
    generation = build_view.with_suffix(".generated")
    roots = (output, build_view.parent)
    with staging_lock(project) as journal:
        recover(journal, (project, *roots))
        regular(active)
        regular(build_view)
        expected = {active: digest(active) if active.exists() else None,
                    build_view: digest(build_view) if build_view.exists() else None,
                    **input_digests}
        previous = load_json(build_view) if build_view.exists() else None
        if previous is not None and (
            previous.get("schemaVersion") != 1 or previous.get("projectRoot") != str(project) or
            previous.get("scope") != scope or previous.get("generation") != str(generation)
        ):
            raise ValueError("Build-local discovery descriptor belongs to another project or scope")
        owned = generated_files(previous, generation) if previous is not None else set()
        for target in owned:
            regular(target)
            expected[target] = digest(target) if target.exists() else None
    with tempfile.TemporaryDirectory(prefix="tye-discovery-") as temporary:
        staging = Path(temporary)
        results, identities, edits = [], set(), []
        assembly = dict(modules=[], resources=dict(dataCatalogs=[], importers=[], representations=[]))
        for identity, rule, entry, processor, candidates in ordered:
            spec = importlib.util.spec_from_file_location("tye_rule_" + hashlib.sha256(identity.encode()).hexdigest(), processor)
            module = importlib.util.module_from_spec(spec)
            context = dict(project_root=project, reference=reference, owners=owners, files=files,
                candidates=candidates, compiler=compiler,
                include_directories=[str(staging / r["id"]) for r in results] + list(includes),
                defines=list(defines), scope=scope, rule=rule, rule_path=entry["path"],
                accept_schema=accept_schema)
            before = set(sys.modules)
            old_search_path = list(sys.path)
            old_bytecode_policy = sys.dont_write_bytecode
            try:
                sys.dont_write_bytecode = True
                # The build-tree SDK ships the helpers next to this runner.
                helpers = Path(__file__).resolve().parent
                if not (helpers / "tagged_declarations.py").is_file():
                    helpers = helpers.parent / "codegen"
                sys.path[:0] = [str(processor.parent), str(helpers)]
                sys.modules[spec.name] = module
                spec.loader.exec_module(module)
                result = module.discover(context)
            finally:
                sys.path[:] = old_search_path
                sys.dont_write_bytecode = old_bytecode_policy
                for name in (set(sys.modules) - before) | {spec.name}:
                    loaded = sys.modules.get(name)
                    filename = getattr(loaded, "__file__", None)
                    if name == spec.name or (filename and Path(filename).resolve().is_relative_to(owners[entry["owner"]]["root"])):
                        sys.modules.pop(name, None)
            if not isinstance(result, dict) or set(result) - {"files", "roles", "definitions", "identities", "edits", "assembly", "inputs"}:
                raise ValueError(f"Invalid processor result: {identity}")
            for source in result.get("inputs", []):
                source = Path(source)
                selected = next((f for f in files if f["path"] == source), None)
                if selected is None:
                    raise ValueError("Processor input is not selected")
                source = within(source, owners[selected["owner"]]["root"])
                if source.stat().st_size > 16 * 1024 * 1024:
                    raise ValueError("Processor inputs must belong to the selected source inventory")
                input_digests[source] = digest(source)
                expected[source] = input_digests[source]
            fragment = result.get("assembly", {})
            if not isinstance(fragment, dict) or set(fragment) - {"modules", "resources"}:
                raise ValueError("Invalid prepared assembly fragment")
            modules = fragment.get("modules", [])
            resources = fragment.get("resources", {})
            if not isinstance(modules, list) or not isinstance(resources, dict) or set(resources) - set(assembly["resources"]):
                raise ValueError("Invalid prepared assembly lists")
            assembly["modules"].extend(modules)
            for key, values in resources.items():
                if not isinstance(values, list):
                    raise ValueError("Prepared resource entries must be arrays")
                assembly["resources"][key].extend(values)
            generated = result.get("files", {})
            roles = result.get("roles", ["runtime", "editor", "ecs"])
            definitions = result.get("definitions", [])
            if not isinstance(generated, dict) or not isinstance(roles, list) or \
                    any(not isinstance(role, str) or not re.fullmatch(r"[A-Za-z0-9_.-]+", role) for role in roles) or \
                    not isinstance(definitions, list) or any(not isinstance(d, str) or not re.fullmatch(r"[A-Za-z_]\w*(?:=[A-Za-z0-9_.-]+)?", d) for d in definitions):
                raise ValueError(f"Invalid processor outputs/target roles: {identity}")
            directory = staging / identity
            directory.mkdir()
            for name, content in generated.items():
                relative = Path(name)
                if relative.is_absolute() or not relative.parts or any(p in ("..", ".") for p in relative.parts) or \
                        any(c in name for c in (';', '\n', '\r', '\\')) or not isinstance(content, (str, bytes)):
                    raise ValueError("Invalid generated file path/content")
                destination = directory / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(content.encode("utf-8") if isinstance(content, str) else content)
            for item in result.get("identities", []):
                key = (item["kind"], item["id"])
                if key in identities:
                    raise ValueError(f"Conflicting discovered identity: {key}")
                identities.add(key)
            for edit in result.get("edits", []):
                if not accept_schema:
                    raise ValueError("Persistent authoring edits require --accept-schema")
                relative = Path(edit["path"])
                if relative.is_absolute() or ".." in relative.parts or not relative.parts or relative.parts[:2] != (".tye", "Schemas"):
                    raise ValueError("Persistent authoring edits must be inside .tye/Schemas")
                target = project / relative
                if target in expected:
                    raise ValueError("Repeated persistent authoring output")
                expected[target] = edit["expected"]
                edits.append((target, edit["content"]))
            results.append(dict(id=identity, owner=entry["owner"], files=sorted(generated),
                roles=roles, definitions=definitions))
        def input_hash(data):
            value = 1469598103934665603
            for byte in data:
                value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
            return f"{value:016x}"
        # Runtime consumes this prepared value and checks its original inputs;
        # it never executes authoring processors or interprets their tags.
        checks = dict(input_digests)
        for path in plan.get("inputs", []):
            path = registered_input(Path(path))
            expected[path] = digest(path)
            # ProjectManager reads and validates live World documents on launch.
            # Saving local entities does not change generated registrations.
            # Keep any explicit rule/processor dependency already in checks.
            if path.suffix.lower() != ".world" or path in input_digests:
                checks[path] = expected[path]
        input_checks = []
        for path, sha in sorted(checks.items()):
            contents = path.read_bytes()
            if hashlib.sha256(contents).hexdigest() != sha:
                raise ValueError("Discovery input changed before publication")
            input_checks.append(dict(path=reference(path), hash=input_hash(contents)))
        result = dict(schemaVersion=1, projectRoot=str(project), assembly=assembly,
            sourceInventory={key:value for key,value in plan.items() if key != "inputs"}, inputChecks=input_checks,
            generation=str(generation), fingerprint=fingerprint.hexdigest(),
            scope=scope, rules=results, sources=[str(f["path"]) for f in files if f["kind"] == "source"],
            compileDefinitions=list(defines),
            sourceScopes={str(f["path"]): f["scope"] for f in files if f["kind"] == "source"},
            includeRoots=list(dict.fromkeys(str(value) for o in owners.values() for value in (o["root"], o["sourceRoot"]))),
            inputs=[str(f["path"]) for f in files], sourcePlan=str(Path(plan_path).absolute()))
        descriptor = staging / "configured.json"
        descriptor.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        current = generated_files(result, generation)
        publications = [(staging / target.relative_to(generation), target)
                        for target in sorted(current)]
        for index, (target, content) in enumerate(edits):
            pending = staging / f".schema-{index}.json"
            pending.write_text(content, encoding="utf-8")
            publications.append((pending, target))
        publications.extend(((descriptor, build_view), (descriptor, active)))
        stage_files(publications, project, replace=True, extra_roots=roots,
                    expected_digests=expected, remove_targets=sorted(owned - current))
        return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source-plan", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--build-view")
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--include-directory", action="append", default=[])
    parser.add_argument("--define", action="append", default=[])
    parser.add_argument("--scope", choices=SCOPES, default="runtime")
    parser.add_argument("--accept-schema", action="store_true")
    args = parser.parse_args()
    try:
        run(args.source_plan, args.output, args.compiler, args.include_directory,
            args.scope, args.accept_schema, args.define, args.build_view)
    except Exception as error:
        parser.exit(1, f"Project discovery failed: {error}\n")


if __name__ == "__main__":
    main()
