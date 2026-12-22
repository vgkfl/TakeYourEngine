"""Exercise catalog publication, restart, changed copies and path rejection."""
import fcntl
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'tools/project'))
from migrate_project_packages import migrate


class Migration(unittest.TestCase):
    def fixture(self,root):
        source=root/'Plugins/packages/example'
        source.mkdir(parents=True)
        (source/'plugin.json').write_text(json.dumps(dict(schemaVersion=2,id='test.example',version='1.0.0',requiredModules=[],sourceRoot='Source',projectConfiguration={})))
        (source/'Source').mkdir();(source/'Source/value.hpp').write_text('original')
        (root/'Plugins/installed.json').write_text(json.dumps(dict(schemaVersion=1,plugins=[dict(manifest='packages/example/plugin.json')])))
        (root/'Plugins/unrelated.txt').write_text('keep')
        return source

    def test_restart_after_catalog_commit(self):
        with tempfile.TemporaryDirectory() as temp:
            root=Path(temp).resolve();source=self.fixture(root);replace=os.replace
            def interrupt(a,b):
                if Path(a)==source:raise RuntimeError('interrupted before archival')
                return replace(a,b)
            with patch('migrate_project_packages.os.replace',side_effect=interrupt):
                with self.assertRaisesRegex(RuntimeError,'interrupted'):migrate(root)
            self.assertTrue(source.exists())
            self.assertTrue(migrate(root))
            catalog=json.loads((root/'.tye/Packages/installed.json').read_text())
            self.assertEqual(catalog['schemaVersion'],2)
            installed=root/'Source/Assets/Packages'/Path(catalog['plugins'][0]['manifest']).parent
            self.assertEqual((installed/'Source/value.hpp').read_text(),'original')
            self.assertEqual((root/'Plugins/unrelated.txt').read_text(),'keep')
            self.assertTrue((root/'.tye/Backups/Packages/layout-migration/installed.legacy.json').exists())
            self.assertFalse(migrate(root))

    def test_copy_recheck_and_active_reader(self):
        with tempfile.TemporaryDirectory() as temp:
            root=Path(temp).resolve();source=self.fixture(root)
            with (root/'Plugins/.tye-use-test.example.lock').open('a+b') as token:
                fcntl.flock(token,fcntl.LOCK_SH)
                with self.assertRaisesRegex(ValueError,'Close sessions'):migrate(root)
            state=json.loads((root/'.tye/Cache/Packages/layout-migration.json').read_text())
            destination=Path(state['entries'][0]['new']);destination.mkdir(parents=True)
            (destination/'plugin.json').write_text('changed')
            with self.assertRaisesRegex(ValueError,'differs'):migrate(root)
            self.assertFalse((root/'.tye/Packages/installed.json').exists())
            self.assertEqual((source/'Source/value.hpp').read_text(),'original')

    def test_symlink_and_untrusted_journal(self):
        with tempfile.TemporaryDirectory() as temp:
            root=Path(temp).resolve();self.fixture(root)
            outside=root/'outside';outside.mkdir();(root/'.tye').symlink_to(outside,target_is_directory=True)
            with self.assertRaisesRegex(ValueError,'symlinks'):migrate(root)
            self.assertEqual(list(outside.iterdir()),[])
            (root/'.tye').unlink();cache=root/'.tye/Cache/Packages';cache.mkdir(parents=True)
            (cache/'layout-migration.json').write_text(json.dumps(dict(schemaVersion=1,phase='preparing',legacyHash='0'*64,entries=[dict(id='test.example',old=str(root/'Plugins/packages/example'),new=str(root/'outside'),files={'plugin.json':'0'*64})],catalog={})))
            with self.assertRaisesRegex(ValueError,'approved layout'):migrate(root)
            self.assertEqual(list(outside.iterdir()),[])


if __name__=='__main__':unittest.main()
