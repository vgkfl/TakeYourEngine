"""Adapter-owned registration declarations; only prepared values reach Host."""
import json
from pathlib import Path
import re
from tagged_declarations import preprocess, QUOTED


def discover(context):
    texts, allowed, _ = preprocess(context, [
        'TYE_PACKAGE_ASSEMBLY(F)=TYE_FOUND_ASSEMBLY(__FILE__,F)',
        'TYE_PACKAGE_MODULE(F)=TYE_FOUND_MODULE(__FILE__,F)',
        'TYE_PACKAGE_HEADERS(F)=TYE_FOUND_HEADERS(__FILE__,F)'])
    assembly = dict(modules=[], resources=dict(dataCatalogs=[], importers=[], representations=[]))
    inputs, seen, headers = set(), set(), {}
    for marker, kind in [('TYE_FOUND_ASSEMBLY', 'assembly'), ('TYE_FOUND_MODULE', 'module'),('TYE_FOUND_HEADERS','headers')]:
        pattern = re.compile(marker + r'\(\s*(' + QUOTED + r')\s*,\s*(' + QUOTED + r')\s*\)')
        for text in texts:
            for match in pattern.finditer(text):
                source, name = map(json.loads, match.groups())
                source = Path(source).resolve(strict=True)
                if source not in allowed or (source, name, kind) in seen:
                    if source not in allowed:
                        raise ValueError('Assembly declaration is outside selected sources')
                    continue
                seen.add((source, name, kind))
                entry = next(f for f in context['files'] if f['path'] == source)
                owner = context['owners'][entry['owner']]
                relative = Path(name)
                if relative.is_absolute() or '..' in relative.parts or not relative.parts:
                    raise ValueError('Package registration paths must stay inside their owner')
                path = (owner['root'] / 'Binaries' / relative if kind == 'module' else source.parent / relative).resolve(strict=True)
                if not path.is_relative_to(owner['root']) or path.is_symlink():
                    raise ValueError('Package registration escaped its owner')
                value = json.loads(path.read_text(encoding='utf-8'))
                if kind == 'module':
                    if value.get('schemaVersion') != 10 or value.get('binary') != path.name.removesuffix('.manifest.json'):
                        raise ValueError('A package needs the real compiled module manifest')
                    assembly['modules'].append(dict(manifest=context['reference'](path), watch=False))
                elif kind=='headers':
                    inputs.add(str(path))
                    if value.get('schemaVersion')!=1 or set(value)!={'schemaVersion','headers'} or not isinstance(value['headers'],dict):
                        raise ValueError('Invalid public header bundle')
                    for name,content in value['headers'].items():
                        logical=Path(name)
                        if logical.is_absolute() or '..' in logical.parts or len(logical.parts)<5 or logical.parts[1]!='include' or logical.parts[2] not in ('Data','Interface','Support') or not isinstance(content,str) or name in headers:
                            raise ValueError('Conflicting or invalid bundled public header')
                        headers[name]=content
                else:
                    inputs.add(str(path))
                    if value.get('schemaVersion') != 1 or set(value) - {'schemaVersion', 'resources', 'modules'}:
                        raise ValueError('Invalid compiled resource registration')
                    for key in assembly['resources']:
                        for entry in value.get('resources', {}).get(key, []):
                            entry = dict(entry)
                            if 'library' in entry:
                                library = owner['root'] / 'Binaries' / entry['library']
                                library = library.resolve(strict=True)
                                if not library.is_relative_to(owner['root']):
                                    raise ValueError('Resource library escaped its package')
                                entry['library'] = context['reference'](library)
                            assembly['resources'][key].append(entry)
            if re.search(r'\b' + marker + r'\s*\(', pattern.sub('', text)):
                raise ValueError('Malformed assembly declaration')
    return dict(files=headers, roles=['runtime','editor','ecs'], inputs=sorted(inputs), assembly=assembly)
