#!/usr/bin/env python3
"""Resolve local include edges; cross-owner edges must use authorized headers.

This is a literal-include boundary checker, not a C preprocessor. It audits all
conditional branches and rejects nonliteral include directives in owned code.
Compiler/target and installed-SDK checks remain separate mandatory gates.
"""
from pathlib import Path
import argparse
import json
import re

EXTENSIONS = {'.h', '.hh', '.hpp', '.hxx', '.inl', '.ipp', '.tpp', '.c', '.cc', '.cpp', '.cxx', '.m', '.mm'}
DIRECTIVE = re.compile(r'^[ \t]*#[ \t]*(?:include|import)[ \t]*(.+?)[ \t]*$', re.M)
LITERAL = re.compile(r'^[<"]([^>"]+)[>"]')
PUBLIC = {'Data', 'Interface', 'Support'}

def owner(path, root):
    parts = path.relative_to(root).parts
    if (parts[:3] == ('resource_modules', 'FBX', 'vendor') or
            parts[:5] == ('packages', 'Fbx', 'Runtime', 'FBX', 'vendor')):
        return None  # Vendored ufbx uses configurable macro includes.
    if len(parts) > 4 and parts[0] == 'packages' and parts[2] == 'Runtime':
        return '/'.join(parts[:4])
    if len(parts) > 2 and parts[0] == 'modules' and parts[1] in {'ordinary', 'core', 'launcher'}:
        return '/'.join(parts[:3])
    if len(parts) > 2 and parts[0] == 'engine' and parts[1] in {'source', 'sdk'}:
        return '/'.join(parts[:3])
    if parts[0] == 'resource_modules' and len(parts) > 1:
        return '/'.join(parts[:2])
    if parts[:3] == ('tests', 'external', 'RealModules'):
        if len(parts) > 4 and parts[3] in {'modules', 'core_modules', 'launcher_modules'}:
            return '/'.join(parts[:5])
        if parts[3] == 'resources':
            return '/'.join(parts[:4])
    if parts[:4] == ('tests', 'fixtures', 'resource_plugins', 'FakeFBX'):
        return '/'.join(parts[:4])
    return None  # Outside this checker's module/SDK/fixture roots.

def category(path, root, owning):
    relative = path.relative_to(root / owning).parts
    if len(relative) >= 4 and relative[0] == 'include':
        if relative[1] in PUBLIC and relative[2] == 'tye':
            return relative[1]
        if relative[1:3] == ('coreOnly', 'tye'):
            return 'coreOnly'
    return None

def audit(root):
    root = root.resolve()
    roots = [root / p for p in ('engine/source', 'engine/sdk', 'modules', 'resource_modules',
        'tests/external/RealModules', 'tests/fixtures/resource_plugins/FakeFBX')]
    roots.extend(p for p in (root / 'packages').glob('*/Runtime/*') if p.is_dir())
    files = sorted({p for base in roots if base.exists() for p in base.rglob('*')
                    if p.is_file() and p.suffix in EXTENSIONS})
    headers = {}
    contracts = {}
    contract_owners = {}
    for p in files:
        own = owner(p, root)
        if own and category(p, root, own):
            suffix = p.relative_to(root / own / 'include').parts
            if not p.resolve().is_relative_to(root / own / 'include' / suffix[0] / 'tye'):
                raise ValueError(f'header alias escapes owner category: {p}')
            logical = '/'.join((Path(own).name, 'include', *suffix))
            # coreOnly/tye/module/ModuleBinaryApi is distinct from legacy public.
            if logical in headers:
                raise ValueError(f'duplicate logical header: {logical}')
            headers[logical] = p
            contracts[p] = (own, category(p, root, own), '/'.join(suffix))
            contract_owners[p.resolve()] = Path(own).name
    authority = root / 'cmake/modules/OwnedHeaderMap.json'
    if authority.exists():
        rows = json.loads(authority.read_text())
        declared = {row['include']: root / row['canonical'] for row in rows}
        if (len(declared) != len(rows) or len(set(declared.values())) != len(rows)
                or set(declared.values()) != set(contracts)):
            raise ValueError('OwnedHeaderMap inventory differs from canonical headers')
        for row in rows:
            path = root / row['canonical']
            physical_owner, physical_category, suffix = contracts[path]
            declared_owner = row['owner']
            if (not declared_owner or declared_owner in {'.', '..'} or
                    any(character in declared_owner for character in ('/', '\\')) or
                    (not physical_owner.startswith('packages/') and
                     declared_owner != Path(physical_owner).name) or
                    row['category'] != physical_category or
                    row['include'] != declared_owner + '/include/' + suffix):
                raise ValueError(f'invalid canonical owner/category: {path}')
            contract_owners[path.resolve()] = declared_owner
        # An implementation group may provide several stable public contracts.
        # Their names come from the same authority used by CMake/install.
        headers = declared
    logical_by_path = {path.resolve(): logical for logical, path in headers.items()}
    errors = []
    real = 'tests/external/RealModules/'
    # Only the native lease fixture builds its own Scene codec.
    fixture_headers = {
        real+'modules/Gameplay/LegacyNativeScene.cpp': {
            'resources/include/Support/tye/scene/SceneResourceData.hpp'},
    }
    real_access = {
        real+'core_modules/Foundation': set(),
        real+'modules/Ecs': {real+'resources'},
        real+'modules/Gameplay': {real+'modules/Ecs', real+'core_modules/Foundation', real+'launcher_modules/AppKitLauncher'},
        real+'launcher_modules/AppKitLauncher': set(),
        real+'modules/Fault': set(),
        real+'resources': {real+'modules/Ecs'},
    }
    kernel_access = {
        'engine/source/common': {'engine/source/common'},
        'engine/source/ResourceManager': {'engine/source/common', 'engine/source/ResourceManager'},
        'engine/source/ModuleManager': {'engine/source/common', 'engine/source/ModuleManager', 'engine/source/ResourceManager'},
        'engine/source/Executor': {'engine/source/common', 'engine/source/ModuleManager', 'engine/source/Executor'},
        'engine/source/Scheduler': {'engine/source/common', 'engine/source/ModuleManager', 'engine/source/Executor', 'engine/source/Scheduler'},
        'engine/source/WorldManager': {'engine/source/common', 'engine/source/ModuleManager', 'engine/source/Executor', 'engine/source/Scheduler', 'engine/source/ResourceManager', 'engine/source/WorldManager'},
        'engine/source/RuntimeControl': {'engine/source/'+n for n in ('common', 'ModuleManager', 'ResourceManager', 'Executor', 'Scheduler', 'WorldManager', 'RuntimeControl')},
        'engine/source/Bootstrapper': {'engine/source/'+n for n in ('common', 'ModuleManager', 'ResourceManager', 'Executor', 'Scheduler', 'WorldManager', 'RuntimeControl', 'Bootstrapper')},
    }
    for source in files:
        own = owner(source, root)
        if not own:
            continue
        # Remove comments and join continued preprocessing lines before matching.
        text = source.read_text().replace('\\\n', '')
        text = re.sub(r'/\*.*?\*/|//[^\n]*', '', text, flags=re.S)
        for match in DIRECTIVE.finditer(text):
            literal = LITERAL.match(match[1])
            if not literal:
                errors.append(f'{source}: nonliteral include requires explicit boundary review')
                continue
            name = literal[1]
            if name.startswith(('tye/', 'coreOnly/')):
                errors.append(f'{source}: obsolete owner-less include {name}')
                continue
            candidates = [source.parent / name, root / name, root / 'engine/source' / name]
            if name in headers:
                candidates.append(headers[name])
            target = next((p.resolve() for p in candidates if p.is_file()), None)
            if target is None:
                if '/include/' in name:
                    errors.append(f'{source}: unresolved local contract {name}')
                continue  # Platform/standard headers are checked by the compiler.
            if not target.is_relative_to(root):
                errors.append(f'{source}: local include escapes repository: {name}')
                continue
            target_owner = owner(target, root)
            target_category = category(target, root, target_owner) if target_owner else None
            if target_category and (target_owner != own or category(source, root, own) != target_category or
                    contract_owners.get(source.resolve()) != contract_owners.get(target)):
                expected = logical_by_path[target]
                if name != expected:
                    errors.append(f'{source}: classified contract must use owner spelling {expected}')
            if target_owner == own:
                if category(source, root, own) in PUBLIC and category(target, root, own) not in PUBLIC:
                    errors.append(f'{source}: public header reaches owner-private implementation {name}')
                # execution's logical contract owner remains separate from executor.
                if '/coreOnly/tye/execution/' in str(source) and '/coreOnly/tye/executor/' in str(target):
                    errors.append(f'{source}: execution contract reaches executor-private header')
                continue
            if not target_owner or not category(target, root, target_owner):
                errors.append(f'{source}: cross-owner private include {name} -> {target}')
                continue
            visibility = category(target, root, target_owner)
            if visibility == 'coreOnly':
                if category(source, root, own) in PUBLIC:
                    errors.append(f'{source}: public header reaches coreOnly {name}')
                if not own.startswith('engine/source/'):
                    errors.append(f'{source}: non-kernel consumer of coreOnly {name}')
                elif target_owner not in kernel_access.get(own, set()):
                    errors.append(f'{source}: undeclared kernel contract owner {target_owner}')
                if own in {'engine/source/WorldManager', 'engine/source/ModuleManager', 'engine/source/ResourceManager', 'engine/source/common'} and '/tye/executor/' in str(target):
                    errors.append(f'{source}: execution consumer reaches executor-private header')
            if (own in real_access and target_owner.startswith(real) and target_owner not in real_access[own]
                    and name not in fixture_headers.get(source.relative_to(root).as_posix(), ())):
                errors.append(f'{source}: undeclared module header owner {target_owner}')
    if errors:
        raise ValueError('\n'.join(errors))
    print(f'Header ownership: {len(files)} files, {len(headers)} unique contracts checked')

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--source-root', required=True)
    args = parser.parse_args()
    audit(Path(args.source_root).resolve())
