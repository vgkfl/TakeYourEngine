import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/project"))
import stage_local_transaction as stage


class StagingTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="tye-stage-regression-")
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name).resolve()
        self.sources = []
        for name in ("module.dylib", "module.manifest.json"):
            source, target = self.root / (name + ".source"), self.root / "Modules" / name
            source.write_bytes(b"new " + name.encode())
            target.parent.mkdir(exist_ok=True)
            target.write_bytes(b"old " + name.encode())
            self.sources.append((source, target))

    def old(self):
        self.assertEqual([target.read_bytes() for _, target in self.sources],
                         [b"old " + target.name.encode() for _, target in self.sources])

    def test_prepare_failure_preserves_all_files(self):
        original = stage.shutil.copy2
        def copy(source, target):
            if source == self.sources[1][0]:
                raise OSError("injected prepare failure")
            return original(source, target)
        with patch.object(stage.shutil, "copy2", copy), self.assertRaises(OSError):
            stage.stage_files(self.sources, self.root, True)
        self.old()
        self.assertFalse(list(self.root.rglob(".tye-stage-*")))

    def test_publish_failure_rolls_back(self):
        original = stage.os.replace
        def replace(source, target):
            if Path(target) == self.sources[1][1]:
                raise OSError("injected publication failure")
            return original(source, target)
        with patch.object(stage.os, "replace", replace), self.assertRaises(OSError):
            stage.stage_files(self.sources, self.root, True)
        self.old()
        self.assertFalse(list(self.root.rglob(".tye-stage-*")))

    def test_obsolete_file_removals_are_transactional(self):
        obsolete = self.root / "obsolete.hpp"
        blocked = self.root / "blocked.hpp"
        obsolete.write_text("old generated source")
        blocked.write_text("other old source")
        original = Path.unlink
        def unlink(path, *args, **kwargs):
            if path == blocked:
                raise OSError("injected removal failure")
            return original(path, *args, **kwargs)
        with patch.object(Path, "unlink", unlink), self.assertRaises(OSError):
            stage.stage_files(self.sources, self.root, True,
                              remove_targets=(obsolete, blocked))
        self.old()
        self.assertEqual(obsolete.read_text(), "old generated source")
        self.assertEqual(blocked.read_text(), "other old source")
        stage.stage_files(self.sources, self.root, True, remove_targets=(obsolete, blocked))
        self.assertFalse(obsolete.exists())
        self.assertFalse(blocked.exists())

    def test_publish_failure_removes_only_new_batch_files(self):
        for _, target in self.sources:
            target.unlink()
        original = stage.os.replace
        def replace(source, target):
            if Path(target) == self.sources[1][1]:
                raise OSError("injected new-file publication failure")
            return original(source, target)
        with patch.object(stage.os, "replace", replace), self.assertRaises(OSError):
            stage.stage_files(self.sources, self.root)
        self.assertTrue(all(not target.exists() for _, target in self.sources))
        self.assertTrue(all(source.exists() for source, _ in self.sources))

    def test_rollback_failure_retains_recoverable_backups(self):
        original = stage.os.replace
        def replace(source, target):
            if Path(target) in (self.sources[0][1], self.sources[1][1]):
                if Path(source).name.startswith(".tye-stage-") and Path(target).read_bytes().startswith(b"new"):
                    raise OSError("injected rollback failure")
                if Path(target) == self.sources[1][1]:
                    raise OSError("injected publication failure")
            return original(source, target)
        with patch.object(stage.os, "replace", replace), self.assertRaises(OSError):
            stage.stage_files(self.sources, self.root, True)
        self.assertTrue((self.root / ".tye/Cache/stage-local.transaction.json").exists())
        stage.stage_files([], self.root)
        self.old()

    def test_process_exit_is_recovered_on_next_run(self):
        code = """
import os, sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import stage_local_transaction as stage
root=Path(sys.argv[2]); original=stage.os.replace
def replace(source,target):
    if Path(target).name=='module.manifest.json': os._exit(23)
    return original(source,target)
stage.os.replace=replace
stage.stage_files([(root/(n+'.source'),root/'Modules'/n) for n in ('module.dylib','module.manifest.json')],root,True)
"""
        result = subprocess.run([sys.executable, "-c", code, str(Path(stage.__file__).parent), str(self.root)], timeout=15)
        self.assertEqual(result.returncode, 23)
        self.assertTrue(self.sources[0][1].read_bytes().startswith(b"new"))
        stage.stage_files([], self.root)
        self.old()

    def test_success_and_idempotence(self):
        self.assertEqual(stage.stage_files(self.sources, self.root, True), 2)
        self.assertEqual(stage.stage_files(self.sources, self.root), 0)
        self.assertFalse((self.root / ".tye/Cache/stage-local.transaction.json").exists())

    def test_preparation_and_journal_exits_are_recovered(self):
        code = """
import os,sys
from pathlib import Path
sys.path.insert(0,sys.argv[1])
import stage_local_transaction as stage
root=Path(sys.argv[2]);point=sys.argv[3]
copy=stage.shutil.copy2;link=stage.os.link;dump=stage.json.dump;write=stage.write_journal
def copy_exit(source,target):
    if point=='partial-copy':
        Path(target).write_bytes(b'partially copied bytes');os._exit(23)
    result=copy(source,target)
    if point=='copied':os._exit(23)
    return result
def link_exit(source,target):
    result=link(source,target)
    if point=='backup':os._exit(23)
    return result
def dump_exit(data,output):
    wanted={'initial-journal':'preparing','publishing-journal':'publishing','commit-journal':'committed'}.get(point)
    if data['phase']==wanted:
        output.write('{partial');output.flush();os._exit(23)
    return dump(data,output)
def write_exit(path,data):
    if point=='before-publish' and data['phase']=='publishing':os._exit(23)
    return write(path,data)
stage.shutil.copy2=copy_exit;stage.os.link=link_exit;stage.json.dump=dump_exit;stage.write_journal=write_exit
stage.stage_files([(root/(n+'.source'),root/'Modules'/n) for n in ('module.dylib','module.manifest.json')],root,True)
"""
        for point in ("initial-journal", "partial-copy", "copied", "backup", "before-publish",
                      "publishing-journal", "commit-journal"):
            with self.subTest(point=point):
                result = subprocess.run([sys.executable, "-c", code, str(Path(stage.__file__).parent),
                                         str(self.root), point], timeout=15)
                self.assertEqual(result.returncode, 23)
                stage.stage_files([], self.root)
                self.old()
                self.assertFalse(list(self.root.rglob(".tye-stage-*")))
                self.assertFalse((self.root / ".tye/Cache/stage-local.transaction.json").exists())
                self.assertFalse((self.root / ".tye/Cache/stage-local.transaction.json.tmp").exists())
                # Recovery is idempotent and a real new staging remains usable.
                stage.stage_files([], self.root)
        self.assertEqual(stage.stage_files(self.sources, self.root, True), 2)

    def test_preparation_recovery_only_removes_journal_owned_files(self):
        unrelated = self.root / "Modules/.tye-stage-user-file"
        unrelated.write_bytes(b"user-owned")
        original = stage.write_journal
        def fail(path, data):
            if data["phase"] == "publishing":
                raise OSError("refuse publication after preparation")
            return original(path, data)
        with patch.object(stage, "write_journal", fail), self.assertRaises(OSError):
            stage.stage_files(self.sources, self.root, True)
        self.old()
        self.assertEqual(unrelated.read_bytes(), b"user-owned")
        self.assertEqual(list(self.root.rglob(".tye-stage-*")), [unrelated])

    def test_legacy_publishing_journal_still_recovers(self):
        journal = self.root / ".tye/Cache/stage-local.transaction.json"
        journal.parent.mkdir(parents=True)
        source, target = self.sources[0]
        backup = target.parent / ".tye-stage-legacy-backup"
        candidate = target.parent / ".tye-stage-legacy-candidate"
        old = stage.digest(target)
        backup.write_bytes(target.read_bytes())
        target.write_bytes(source.read_bytes())
        # Older tools recorded only publishing/committed, with mkstemp names.
        stage.write_journal(journal, dict(phase="publishing", entries=[dict(
            target=str(target), candidate=str(candidate), backup=str(backup), old=old, new=stage.digest(source))]))
        stage.stage_files([], self.root)
        self.old()
        self.assertFalse(journal.exists())
        self.assertFalse(backup.exists())

    def test_requires_explicit_replace(self):
        with self.assertRaises(ValueError):
            stage.stage_files(self.sources, self.root)
        self.old()

    def test_parent_escape_is_rejected_before_preparation(self):
        with self.assertRaises(ValueError):
            stage.stage_files([(self.sources[0][0], self.root / "../escaped.dylib")], self.root, True)
        self.old()

    def test_concurrent_stager_is_rejected(self):
        with stage.staging_lock(self.root):
            with self.assertRaises(BlockingIOError):
                stage.stage_files([], self.root)
        stage.stage_files([], self.root)
        self.old()

    def test_both_cli_entrypoints_keep_the_old_package_on_copy_failure(self):
        project = "hub"
        base = Path(__file__).resolve().parents[2]
        script = base / project / "tools/stage_local.py"
        spec = importlib.util.spec_from_file_location(project, script)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        root = self.root / project
        root.mkdir()
        module.ROOT = root
        build_bin = root / "build/bin"
        manager = build_bin / "project_manager/tye_default_project_manager.dylib"
        manager.parent.mkdir(parents=True)
        artifacts = [manager]
        for name in ('AssemblyAuthoring','ComponentAuthoring','TransformEcs','RenderEcs',
                     'GameUi','SceneDocument','SceneContent','EditorWindows'):
            package=build_bin.parent/'package-bundles'/name
            (package/'Source').mkdir(parents=True)
            (package/'plugin.json').write_text(json.dumps(dict(schemaVersion=2,id=name,version='1.0.0',requiredModules=[],sourceRoot='Source',projectConfiguration={})))
            (package/'Source/new.hpp').write_text('new package content')
            prior=root/'.tye/Build/PackageBundles'/name
            prior.mkdir(parents=True);(prior/'removed.hpp').write_text('old package content')
        artifacts += [(build_bin / "default-project" if name in module.DEFAULT_PROJECT_MODULES else build_bin) /
                      (name + ".dylib") for name in module.MODULES]
        module.LIGHTING_NOTICE = root / "notice.md"
        module.LIGHTING_NOTICE.write_text("notice")
        output = root / ".tye/Build/Modules"
        args = [str(script), "--build-bin", str(build_bin), "--replace-staged"]
        for binary in artifacts:
            binary.parent.mkdir(parents=True, exist_ok=True)
            binary.write_text("new binary")
            Path(str(binary) + ".manifest.json").write_text("new manifest")
        output.mkdir(parents=True)
        (output / manager.name).write_text("old binary")
        (output / (manager.name + ".manifest.json")).write_text("old manifest")
        original = stage.shutil.copy2
        def copy(source, target):
            if Path(source) == Path(str(manager) + ".manifest.json"):
                raise OSError("injected manifest copy failure")
            return original(source, target)
        with patch.object(sys, "argv", args), patch.object(stage.shutil, "copy2", copy), self.assertRaises(OSError):
            module.main()
        self.assertEqual((output / manager.name).read_text(), "old binary")
        self.assertEqual((output / (manager.name + ".manifest.json")).read_text(), "old manifest")
        self.assertTrue((root/'.tye/Build/PackageBundles/RenderEcs/removed.hpp').is_file())
        with patch.object(sys, "argv", args):
            self.assertEqual(module.main(), 0)
        self.assertEqual((output / manager.name).read_text(), "new binary")
        self.assertEqual((output / (manager.name + ".manifest.json")).read_text(), "new manifest")
        self.assertFalse((root/'.tye/Build/PackageBundles/RenderEcs/removed.hpp').exists())
        self.assertEqual((root/'.tye/Build/PackageBundles/RenderEcs/Source/new.hpp').read_text(),'new package content')


if __name__ == "__main__":
    unittest.main()
