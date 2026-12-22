"""Check warning flags on real SDK and kernel compilation commands."""
import json
from pathlib import Path
import shlex
import sys


def main():
    source, database = map(Path, sys.argv[1:])
    expected = {
        'engine/source/Bootstrapper/base/DefaultStartMethod.cpp',
        'engine/sdk/ModuleSdk/source/SystemHost.cpp',
        'engine/source/common/BudgetLedger.cpp',
        'engine/source/common/NativeLibrary.cpp',
    }
    seen = set()
    for entry in json.loads(database.read_text(encoding='utf-8')):
        path = Path(entry['file']).resolve()
        try:
            relative = path.relative_to(source.resolve()).as_posix()
        except ValueError:
            continue
        if relative not in expected:
            continue
        arguments = entry.get('arguments')
        if arguments is None:
            arguments = shlex.split(entry['command'])
        compiler = Path(arguments[0]).name.lower()
        required = ({'/W4', '/permissive-', '/utf-8'}
                    if compiler in {'cl', 'cl.exe', 'clang-cl', 'clang-cl.exe'}
                    else {'-Wall', '-Wextra', '-Wpedantic'})
        missing = required - set(arguments)
        if missing:
            raise ValueError(f'{relative}: missing compiler warning flags {sorted(missing)}')
        seen.add(relative)
    if seen != expected:
        raise ValueError(f'Missing SDK/kernel compiler inputs: {sorted(expected - seen)}')
    print('SDK, support libraries and default StartMethod compile with project warning flags.')


if __name__ == '__main__':
    main()
