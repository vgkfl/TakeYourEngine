"""Publish a complete built package; retain/recover the previous directory."""
import argparse
from contextlib import contextmanager
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from stage_local_transaction import digest, write_journal


def inventory(root):
    result = {}
    for path in sorted(root.rglob('*')):
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise ValueError(f'Unsupported package entry: {path}')
        if path.is_file():
            result[path.relative_to(root).as_posix()] = digest(path)
    return result


def remove_owned(path):
    if path.is_symlink():
        raise ValueError(f'Package publication directory is a symlink: {path}')
    if path.exists():
        shutil.rmtree(path)


def recover(destination, journal, previous):
    if not journal.exists():
        return
    if journal.is_symlink() or previous.is_symlink():
        raise ValueError('Package publication recovery paths cannot be symlinks')
    state = json.loads(journal.read_text())
    candidate = Path(state['candidate'])
    if candidate.parent != destination.parent or not candidate.name.startswith('.' + destination.name + '.candidate-') or candidate.is_symlink():
        raise ValueError('Invalid package publication recovery path')
    if state['phase'] == 'publishing':
        if previous.exists():
            remove_owned(destination)
            os.replace(previous, destination)
        elif not state['hadPrevious']:
            remove_owned(destination)
    elif state['phase'] not in {'preparing', 'committed'}:
        raise ValueError('Unknown package publication recovery phase')
    remove_owned(candidate)
    journal.unlink()


def publish(source, destination, binaries=(), author=None, importer=None, hook=lambda phase: None, header_map=None):
    source = Path(source).resolve(strict=True)
    destination = Path(destination).absolute()
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.is_symlink() or any(p.is_symlink() for p in destination.parents) or source == destination or source in destination.parents or destination in source.parents:
        raise ValueError('Package input and output must be separate canonical directories')
    previous = destination.with_name('.' + destination.name + '.previous')
    journal = destination.with_name('.' + destination.name + '.publish.json')
    lock = destination.with_name('.' + destination.name + '.publish.lock')
    descriptor = os.open(lock, os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    try:
        fcntl.flock(descriptor, fcntl.LOCK_EX)
        recover(destination, journal, previous)
        remove_owned(previous)  # derived backup from the preceding successful build
        candidate = Path(tempfile.mkdtemp(prefix='.' + destination.name + '.candidate-', dir=destination.parent))
        state = dict(phase='preparing', candidate=str(candidate), hadPrevious=destination.exists())
        write_journal(journal, state)
        try:
            original = inventory(source)
            binary_inputs={}
            shutil.copytree(source, candidate, dirs_exist_ok=True)
            (candidate / 'Binaries').mkdir(exist_ok=True)
            for binary in binaries:
                binary = Path(binary).resolve(strict=True)
                if not binary.is_file():
                    raise ValueError('Package binary must be a file')
                binary_inputs[binary]=digest(binary)
                shutil.copyfile(binary, candidate / 'Binaries' / binary.name)
                if digest(candidate/'Binaries'/binary.name)!=binary_inputs[binary]:
                    raise ValueError('Binary changed while copying package')
            hook('copied')
            if author:
                subprocess.run([str(author), str(candidate / 'Source/Registration.generated.json'), importer], check=True, timeout=120)
            if header_map:
                header_identity=digest(Path(header_map))
                repository=Path(header_map).resolve(strict=True).parents[2]
                rows=json.loads(Path(header_map).read_text())
                headers={}
                for row in rows:
                    canonical=repository/row['canonical']
                    if canonical.is_relative_to(source) and row['category']!='coreOnly':
                        headers[row['include']]=canonical.read_text(encoding='utf-8')
                (candidate/'Source').mkdir(exist_ok=True)
                (candidate/'Source/PublicHeaders.generated.json').write_text(json.dumps(dict(schemaVersion=1,headers=headers),ensure_ascii=False),encoding='utf-8')
            manifest = json.loads((candidate / 'plugin.json').read_text())
            if manifest.get('schemaVersion') not in (1, 2) or not manifest.get('id') or not manifest.get('version'):
                raise ValueError('Invalid package manifest')
            if inventory(source) != original:
                raise ValueError('Package source changed while preparing the candidate')
            if any(digest(path)!=identity for path,identity in binary_inputs.items()) or (header_map and digest(Path(header_map))!=header_identity):
                raise ValueError('Package binary or header inventory changed before publication')
            for sidecar in (candidate / 'Binaries').glob('*.manifest.json'):
                info = json.loads(sidecar.read_text())
                if info.get('schemaVersion') != 10 or info.get('binary') != sidecar.name.removesuffix('.manifest.json') or not sidecar.with_name(info['binary']).is_file():
                    raise ValueError('Package sidecar does not match its complete binary')
            hook('prepared')
            state['phase'] = 'publishing'
            write_journal(journal, state)
            if destination.exists():
                os.replace(destination, previous)
            hook('retired')
            os.replace(candidate, destination)
            hook('published')
            state['phase'] = 'committed'
            write_journal(journal, state)
            journal.unlink()
        except BaseException:
            recover(destination, journal, previous)
            raise
    finally:
        os.close(descriptor)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', required=True, type=Path)
    parser.add_argument('--destination', required=True, type=Path)
    parser.add_argument('--binary', action='append', default=[])
    parser.add_argument('--author')
    parser.add_argument('--importer')
    parser.add_argument('--header-map')
    args = parser.parse_args()
    publish(args.source, args.destination, args.binary, args.author, args.importer,header_map=args.header_map)


if __name__ == '__main__':
    main()
