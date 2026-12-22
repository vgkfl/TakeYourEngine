import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/project'))
from package_bundle import publish

with tempfile.TemporaryDirectory(prefix='tye-package-publish-') as temporary:
    root = Path(temporary).resolve()
    source = root / 'source'; source.mkdir()
    (source / 'plugin.json').write_text(json.dumps(dict(schemaVersion=2, id='test.bundle', version='1')))
    (source / 'Old.tyerule.json').write_text('old')
    destination = root / 'bundle'
    publish(source, destination)
    (source / 'Old.tyerule.json').unlink()
    (source / 'New.hpp').write_text('new')
    for stage in ('copied', 'prepared', 'retired', 'published'):
        def reject(phase):
            if phase == stage:
                raise RuntimeError('publication fault')
        try:
            publish(source, destination, hook=reject)
            raise AssertionError('Fault accepted')
        except RuntimeError:
            pass
        assert (destination / 'Old.tyerule.json').read_text() == 'old'
        assert not (destination / 'New.hpp').exists()
    # A killed publisher leaves the exact journal/backup; next call restores
    # that state before preparing the new complete directory.
    for stage in ('retired', 'published'):
        script = "from package_bundle import publish; import os,sys; publish(sys.argv[1],sys.argv[2],hook=lambda phase: os._exit(73) if phase==sys.argv[3] else None)"
        env = dict(os.environ, PYTHONPATH=str(Path(__file__).resolve().parents[2] / 'tools/project'))
        result = subprocess.run([sys.executable, '-c', script, str(source), str(destination), stage], env=env)
        assert result.returncode == 73
        publish(source, destination)
        assert not (destination / 'Old.tyerule.json').exists()
        assert (destination / 'New.hpp').read_text() == 'new'
    assert not list(root.glob('*.publish.json'))
    binary=root/'input.bin';binary.write_bytes(b'old')
    def changed_binary(phase):
        if phase=='copied':binary.write_bytes(b'new')
    try:
        publish(source,destination,[binary],hook=changed_binary)
        raise AssertionError('Changing binary accepted')
    except ValueError:
        pass
    assert not (destination/'Binaries/input.bin').exists()
print('Package publication: removed inputs, preparation/publication failure preservation, interrupted recovery=ok')
