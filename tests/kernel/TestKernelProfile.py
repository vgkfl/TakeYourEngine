import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
import subprocess
import sys
from argparse import Namespace
import threading
import signal
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/packaging"))
import package_kernel as packaging

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("kernel_profile", ROOT / "tools/packaging/kernel_profile.py")
profile = importlib.util.module_from_spec(spec)
spec.loader.exec_module(profile)


class KernelProfileTests(unittest.TestCase):
    def package_args(self, root, name, enabled):
        config = root / (name + ".json")
        config.write_text(json.dumps({"schemaVersion": 1, "features": {"executionDiagnostics": enabled}}))
        tools = root / "tools"
        tools.mkdir(exist_ok=True)
        for name in ("cmake", "ctest"):
            (tools / name).touch()
            (tools / name).chmod(0o755)
        return Namespace(config=config, validate_only=False, build_dir=root / "build",
                         output=root / config.stem, jobs=1, cmake=str(tools / "cmake"),
                         c_compiler=None, cxx_compiler=None)

    def package_stage(self, args, argv, **kwargs):
        # Only external compiler/test/install commands are substituted here.
        # Original profile freezing, directory validation and publication run.
        argv = list(map(str, argv))
        if "-S" in argv:
            (args.build_dir / "CMakeCache.txt").write_text(
                f"TYE_KERNEL_PACKAGE_ONLY:BOOL=ON\nCMAKE_HOME_DIRECTORY:INTERNAL={ROOT}\n")
        if "--install" in argv:
            candidate = Path(argv[argv.index("--prefix") + 1])
            candidate.mkdir(parents=True)
            frozen = profile.load_profile(args.build_dir / "kernel-package-input.json")
            (candidate / "kernel-features.json").write_text(json.dumps(profile.feature_manifest(frozen)))
            (candidate / "payload").write_text("new kernel")
        return subprocess.CompletedProcess(argv, 0, stdout="", stderr="")

    def parse(self, text):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "配置 kernel.json"
            path.write_text(text, encoding="utf-8")
            return profile.load_profile(path)

    def test_shipped_profiles_and_stable_identity(self):
        full = profile.load_profile(ROOT / "engine/config/kernel/full.json")
        lean = profile.load_profile(ROOT / "engine/config/kernel/runtime.json")
        self.assertTrue(full["features"]["executionDiagnostics"])
        self.assertFalse(lean["features"]["executionDiagnostics"])
        self.assertEqual(full, profile.load_profile())
        self.assertNotEqual(profile.feature_manifest(full)["profileSha256"],
                            profile.feature_manifest(lean)["profileSha256"])
        reordered = self.parse('{"features":{"executionDiagnostics":true},"schemaVersion":1}')
        self.assertEqual(profile.feature_manifest(full), profile.feature_manifest(reordered))

    def test_exact_size_utf8_and_deep_input_rejection(self):
        text = profile.canonical_profile(profile.load_profile())
        self.assertEqual(self.parse(text + ' ' * (profile.MAX_PROFILE_BYTES - len(text))), profile.load_profile())
        for data in (b'\xff', b'\xef\xbb\xbf' + text.encode(),
                     ('[' * 1500 + '0' + ']' * 1500).encode()):
            with self.subTest(data=data[:20]), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                config = root/'input.json'; config.write_bytes(data)
                result = subprocess.run([sys.executable, str(ROOT/'tools/packaging/package_kernel.py'),
                                         '--config', str(config), '--build-dir', str(root/'build'),
                                         '--output', str(root/'output')], capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 1)
                self.assertNotIn('Traceback', result.stderr)
                self.assertFalse((root/'build').exists())
                self.assertFalse((root/'output').exists())

    def test_preflight_path_and_cache_matrix(self):
        for route in ('source-parent', 'source-alias', 'nested-build', 'nested-output', 'nonempty', 'foreign', 'development', 'jobs', 'ctest'):
            with self.subTest(route=route), tempfile.TemporaryDirectory() as directory:
                root = Path(directory).resolve()
                args = self.package_args(root, 'runtime', False)
                keep = root/'keep'; keep.write_text('user input')
                original_cache = None
                if route == 'source-parent': args.build_dir = ROOT.parent
                elif route == 'source-alias':
                    args.build_dir = root/'source alias'; args.build_dir.symlink_to(ROOT, target_is_directory=True)
                elif route == 'nested-build': args.output = args.build_dir/'runtime'
                elif route == 'nested-output': args.build_dir = args.output/'build'
                elif route == 'nonempty':
                    args.build_dir.mkdir(); (args.build_dir/'keep').write_text('user input')
                elif route in ('foreign', 'development'):
                    args.build_dir.mkdir()
                    original_cache = ('TYE_KERNEL_PACKAGE_ONLY:BOOL=ON\nCMAKE_HOME_DIRECTORY:INTERNAL=/other/source\n'
                                      if route == 'foreign' else f'CMAKE_HOME_DIRECTORY:INTERNAL={ROOT}\n')
                    (args.build_dir/'CMakeCache.txt').write_text(original_cache)
                elif route == 'jobs': args.jobs = 0
                elif route == 'ctest': (root/'tools/ctest').unlink()
                with mock.patch.object(packaging, 'run') as run, self.assertRaises(ValueError):
                    packaging.build_package(args)
                run.assert_not_called()
                self.assertEqual(keep.read_text(), 'user input')
                if original_cache is not None:
                    self.assertEqual((args.build_dir/'CMakeCache.txt').read_text(), original_cache)

    def test_explicit_cmake_command_resolves_from_path(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            args = self.package_args(root, 'runtime', False)
            args.cmake = 'cmake'
            commands = []
            def stage(argv, **kwargs):
                commands.append(list(map(str, argv)))
                return self.package_stage(args, argv, **kwargs)
            with mock.patch.dict(packaging.os.environ, {'PATH': str(root/'tools')}), \
                 mock.patch.object(packaging, 'run', side_effect=stage), mock.patch.object(packaging, 'verify_runtime'):
                packaging.build_package(args)
            self.assertEqual(commands[0][0], str(root/'tools/cmake'))
            self.assertTrue((args.output/'kernel-package.json').is_file())

    def test_cache_comments_do_not_authorize_another_build(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            args = self.package_args(root, 'runtime', False)
            args.build_dir.mkdir()
            text = (f'//TYE_KERNEL_PACKAGE_ONLY:BOOL=ON\n//CMAKE_HOME_DIRECTORY:INTERNAL={ROOT}\n'
                    'TYE_KERNEL_PACKAGE_ONLY:BOOL=OFF\nCMAKE_HOME_DIRECTORY:INTERNAL=/another/project\n')
            (args.build_dir/'CMakeCache.txt').write_text(text)
            frozen = args.build_dir/'kernel-package-input.json'; frozen.write_text('user frozen input')
            with mock.patch.object(packaging, 'run', side_effect=ValueError('Unexpected configure')) as run, self.assertRaises(ValueError):
                packaging.build_package(args)
            self.assertEqual(frozen.read_text(), 'user frozen input')
            self.assertEqual((args.build_dir/'CMakeCache.txt').read_text(), text)
            run.assert_not_called()

    def test_owned_configuration_reuse_and_invalidation(self):
        for route in ('same', 'profile', 'compiler', 'suppressed', 'marker', 'metadata', 'generator', 'cmake'):
            with self.subTest(route=route), tempfile.TemporaryDirectory() as directory:
                root = Path(directory).resolve()
                args = self.package_args(root, 'first', False)
                commands = []
                def stage(argv, **kwargs):
                    values = list(map(str, argv)); commands.append(values)
                    result = self.package_stage(args, argv, **kwargs)
                    if '-S' in values:
                        for name in ('cc', 'c++'):
                            (root/'tools'/name).touch(); (root/'tools'/name).chmod(0o755)
                        entries = {'TYE_KERNEL_PACKAGE_ONLY': 'ON', 'CMAKE_HOME_DIRECTORY': str(ROOT),
                                   'CMAKE_BUILD_TYPE': 'Release', 'TYE_KERNEL_PROFILE': str(args.build_dir/'kernel-package-input.json'),
                                   'CMAKE_COMMAND': values[0], 'CMAKE_GENERATOR': 'Unix Makefiles',
                                   'CMAKE_C_COMPILER': args.c_compiler or str(root/'tools/cc'),
                                   'CMAKE_CXX_COMPILER': str(root/'tools/c++')}
                        (args.build_dir/'CMakeCache.txt').write_text(''.join(f'{k}:STRING={v}\n' for k,v in entries.items()))
                        # The original owner check requires its actual BOOL/INTERNAL record types.
                        with (args.build_dir/'CMakeCache.txt').open('a') as cache:
                            cache.write(f'TYE_KERNEL_PACKAGE_ONLY:BOOL=ON\nCMAKE_HOME_DIRECTORY:INTERNAL={ROOT}\n')
                        generated = args.build_dir/'kernel-profile'; generated.mkdir(exist_ok=True)
                        value = profile.load_profile(args.config); expected = profile.feature_manifest(value)
                        (generated/'kernel-profile.json').write_text(profile.canonical_profile(value))
                        (generated/'kernel-features.json').write_text(json.dumps(expected))
                        (generated/'KernelProfile.cmake').write_text(
                            f"set(TYE_KERNEL_EXECUTION_DIAGNOSTICS {int(value['features']['executionDiagnostics'])})\n"
                            f"set(TYE_KERNEL_PROFILE_SHA256 {expected['profileSha256']})\n")
                        (args.build_dir/'Makefile').write_text('--check-build-system CMakeFiles/Makefile.cmake 0\n')
                        (args.build_dir/'CMakeFiles').mkdir(exist_ok=True)
                        (args.build_dir/'CMakeFiles/Makefile.cmake').touch()
                    return result
                with mock.patch.object(packaging, 'run', side_effect=stage), mock.patch.object(packaging, 'verify_runtime'):
                    packaging.build_package(args)
                    commands.clear(); args.output = root/'second'
                    if route == 'profile':
                        args.config.write_text(profile.canonical_profile({'schemaVersion': 1, 'features': {'executionDiagnostics': True}}))
                    elif route == 'compiler': args.c_compiler = str(root/'tools/another compiler')
                    elif route == 'suppressed':
                        with (args.build_dir/'CMakeCache.txt').open('a') as cache: cache.write('CMAKE_SUPPRESS_REGENERATION:BOOL=ON\n')
                    elif route == 'marker': (args.build_dir/'Makefile').write_text('# no regeneration\n')
                    elif route == 'metadata': (args.build_dir/'kernel-profile/kernel-features.json').write_text('{}')
                    elif route == 'generator':
                        with (args.build_dir/'CMakeCache.txt').open('a') as cache: cache.write('CMAKE_GENERATOR:INTERNAL=Other\n')
                    elif route == 'cmake':
                        (root/'tools/cmake-other').touch(); (root/'tools/cmake-other').chmod(0o755)
                        args.cmake = str(root/'tools/cmake-other')
                    packaging.build_package(args)
                configured = any('-S' in argv for argv in commands)
                self.assertEqual(configured, route != 'same')
                self.assertTrue(any('--build' in argv for argv in commands))
                self.assertTrue(any(Path(argv[0]).name == 'ctest' for argv in commands))
                self.assertTrue(any('--install' in argv for argv in commands))
                self.assertTrue((args.output/'kernel-package.json').is_file())

    def test_native_dependency_closure(self):
        for platform in ('darwin', 'linux'):
            for route in ('valid', 'absolute', 'search-escape', 'missing'):
                with self.subTest(platform=platform, route=route), tempfile.TemporaryDirectory() as directory:
                    root = Path(directory).resolve()
                    (root/'bin').mkdir(); (root/'lib').mkdir()
                    magic = b'\xcf\xfa\xed\xfe' if platform == 'darwin' else b'\x7fELF'
                    (root/'bin/tye_host').write_bytes(magic)
                    library = 'libtbb.12.dylib' if platform == 'darwin' else 'libtbb.so.12'
                    (root/'lib'/library).write_bytes(magic)
                    def inspect(argv, **kwargs):
                        if platform == 'darwin':
                            if '-l' in argv:
                                value = '@loader_path/../../outside' if route == 'search-escape' else '@loader_path/../lib'
                                text = f'cmd LC_RPATH\ncmdsize 48\npath {value} (offset 12)\n'
                            else:
                                name = '/tmp/external.dylib' if route == 'absolute' else '@rpath/missing.dylib' if route == 'missing' else '@rpath/'+library
                                text = f'image:\n\t{name} (compatibility version 1.0.0, current version 1.0.0)\n'
                        else:
                            name = '/tmp/external.so' if route == 'absolute' else 'missing.so' if route == 'missing' else library
                            value = '$ORIGIN/../../outside' if route == 'search-escape' else '$ORIGIN/../lib'
                            text = f'(NEEDED) Shared library: [{name}]\n(RUNPATH) Library runpath: [{value}]\n'
                        return subprocess.CompletedProcess(argv, 0, stdout=text, stderr='')
                    with mock.patch.object(packaging.sys, 'platform', platform), mock.patch.object(packaging, 'run', side_effect=inspect):
                        if route == 'valid': packaging.verify_native_dependencies(root)
                        else:
                            with self.assertRaises(ValueError): packaging.verify_native_dependencies(root)

    def test_each_prepublication_failure_preserves_output_and_releases_build(self):
        for phase in ('configure', 'build', 'ctest', 'install', 'metadata', 'symlink', 'verify', 'hash', 'publish'):
            with self.subTest(phase=phase), tempfile.TemporaryDirectory() as directory:
                root = Path(directory).resolve()
                args = self.package_args(root, 'runtime', False)
                old = root/'existing-package'; old.mkdir(); (old/'keep').write_text('previous package')
                def stage(argv, **kwargs):
                    result = self.package_stage(args, argv, **kwargs)
                    values = list(map(str, argv))
                    current = 'configure' if '-S' in values else 'build' if '--build' in values else 'install' if '--install' in values else 'ctest'
                    if current == phase:
                        raise subprocess.CalledProcessError(17, values)
                    if current == 'install' and phase == 'metadata':
                        candidate = Path(values[values.index('--prefix')+1])
                        (candidate/'kernel-features.json').write_text('{}')
                    if current == 'install' and phase == 'symlink':
                        candidate = Path(values[values.index('--prefix')+1])
                        (candidate/'linked user file').symlink_to(old/'keep')
                    return result
                with mock.patch.object(packaging, 'run', side_effect=stage), \
                     mock.patch.object(packaging, 'verify_runtime', side_effect=ValueError('verify fault') if phase == 'verify' else None) as verify, \
                     mock.patch.object(packaging, 'file_sha256', side_effect=OSError('hash fault') if phase == 'hash' else packaging.file_sha256), \
                     mock.patch.object(packaging, 'publish_new_directory', side_effect=PermissionError('publish fault') if phase == 'publish' else packaging.publish_new_directory), \
                     self.assertRaises((subprocess.CalledProcessError, ValueError, OSError)):
                    packaging.build_package(args)
                if phase == 'symlink': verify.assert_not_called()
                self.assertFalse(args.output.exists())
                self.assertEqual((old/'keep').read_text(), 'previous package')
                self.assertFalse(list(root.glob('.runtime-preparing-*')))
                with packaging.package_build_lock(args.build_dir): pass
                with mock.patch.object(packaging, 'run', side_effect=lambda argv, **kw: self.package_stage(args, argv, **kw)), \
                     mock.patch.object(packaging, 'verify_runtime'):
                    packaging.build_package(args)
                self.assertTrue((args.output/'kernel-package.json').is_file())

    def test_interrupted_install_keeps_target_and_releases_build(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            args = self.package_args(root, 'runtime', False)
            old = root/'existing-package'; old.mkdir(); (old/'keep').write_text('previous package')
            script = '''import os, signal, sys
sys.path.insert(0, sys.argv[1])
from TestKernelProfile import KernelProfileTests, packaging
case = KernelProfileTests()
args = case.package_args(__import__('pathlib').Path(sys.argv[2]), 'runtime', False)
def interrupted(argv, **kwargs):
    result = case.package_stage(args, argv, **kwargs)
    if '--install' in list(map(str, argv)):
        os.kill(os.getpid(), signal.SIGKILL)
    return result
packaging.run = interrupted
packaging.build_package(args)
'''
            result = subprocess.run([sys.executable, '-c', script, str(Path(__file__).resolve().parent), str(root)],
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, -signal.SIGKILL, result.stderr)
            self.assertFalse(args.output.exists())
            self.assertEqual((old/'keep').read_text(), 'previous package')
            remnants = list(root.glob('.runtime-preparing-*'))
            self.assertEqual(len(remnants), 1)
            with packaging.package_build_lock(args.build_dir): pass
            with mock.patch.object(packaging, 'run', side_effect=lambda argv, **kw: self.package_stage(args, argv, **kw)), \
                 mock.patch.object(packaging, 'verify_runtime'):
                packaging.build_package(args)
            self.assertTrue((args.output/'kernel-package.json').is_file())
            self.assertTrue(remnants[0].exists(), 'Retry must not delete a previous process directory without ownership evidence')

    def test_real_atomic_publish_has_one_winner_and_no_fallback(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            sources = [root/'a', root/'b']; output = root/'published'
            for source in sources:
                source.mkdir(); (source/'marker').write_text(source.name)
            barrier = threading.Barrier(3); outcomes = []
            def publish(source):
                barrier.wait(5)
                try:
                    packaging.publish_new_directory(source, output)
                    outcomes.append((source.name, None))
                except OSError as error:
                    outcomes.append((source.name, error))
            workers = [threading.Thread(target=publish, args=(source,)) for source in sources]
            for worker in workers: worker.start()
            barrier.wait(5)
            for worker in workers: worker.join(5)
            self.assertFalse(any(worker.is_alive() for worker in workers))
            winners = [name for name, error in outcomes if error is None]
            losers = [name for name, error in outcomes if isinstance(error, FileExistsError)]
            self.assertEqual(len(winners), 1); self.assertEqual(len(losers), 1)
            self.assertEqual((output/'marker').read_text(), winners[0])
            self.assertEqual((root/losers[0]/'marker').read_text(), losers[0])
            with mock.patch.object(packaging.ctypes, 'CDLL', return_value=object()), \
                 mock.patch.object(Path, 'rename') as ordinary, self.assertRaises(OSError):
                packaging.publish_new_directory(root/losers[0], root/'unsupported')
            ordinary.assert_not_called()

    def test_reject_unsupported_ambiguous_or_mistyped_inputs(self):
        invalid = ["[]", "null", "{}",
                   '{"schemaVersion":2,"features":{"executionDiagnostics":false}}',
                   '{"schemaVersion":true,"features":{"executionDiagnostics":false}}',
                   '{"schemaVersion":1,"features":{"executionDiagnostics":0}}',
                   '{"schemaVersion":1,"features":{"executionDiagnostics":"off"}}',
                   '{"schemaVersion":1,"features":{"executionDiagnostics":false,"moduleHotReload":false}}',
                   '{"schemaVersion":1,"features":{}}',
                   '{"schemaVersion":1,"features":{"executionDiagnostics":false},"modules":[]}',
                   '{"schemaVersion":1,"schemaVersion":1,"features":{"executionDiagnostics":false}}',
                   '{"schemaVersion":1,"features":{"executionDiagnostics":false,"executionDiagnostics":true}}',
                   " " * (profile.MAX_PROFILE_BYTES + 1)]
        for text in invalid:
            with self.subTest(text=text[:100]), self.assertRaises(ValueError):
                self.parse(text)

    def test_packaging_validation_has_no_build_side_effects(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            config = root / "kernel.json"
            build = root / "build"
            output = root / "runtime"
            config.write_text('{"schemaVersion":1,"features":{"executionDiagnostics":"false"}}')
            command = [sys.executable, str(ROOT / "tools/packaging/package_kernel.py"), "--config", str(config),
                       "--build-dir", str(build), "--output", str(output)]
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(build.exists())
            self.assertFalse(output.exists())
            config.write_text(profile.canonical_profile(profile.load_profile()))
            output.mkdir()
            (output / "previous-package").write_text("preserve")
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(build.exists())
            self.assertEqual((output / "previous-package").read_text(), "preserve")

    def test_packaging_rejects_foreign_build_and_nested_output(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build = root / "build"
            build.mkdir()
            cache = build / "CMakeCache.txt"
            cache.write_text("user build: do not reconfigure\n")
            for output in (root / "runtime", build / "runtime"):
                result = subprocess.run([sys.executable, str(ROOT / "tools/packaging/package_kernel.py"),
                                         "--build-dir", str(build), "--output", str(output)],
                                        capture_output=True, text=True, timeout=10)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(cache.read_text(), "user build: do not reconfigure\n")
                self.assertFalse(output.exists())

    def test_publication_does_not_replace_late_directory_or_dangling_link(self):
        for kind in ("directory", "dangling-link"):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as directory:
                root = Path(directory).resolve()
                args = self.package_args(root, "runtime", False)
                exists = Path.exists
                observations = 0
                original_inode = None

                def appear_after_absent_observation(path):
                    nonlocal observations, original_inode
                    if path == args.output:
                        observations += 1
                        if observations == 3:
                            if kind == "directory":
                                path.mkdir()
                            else:
                                path.symlink_to(root / "missing user target")
                            original_inode = path.lstat().st_ino
                            return False
                    return exists(path)

                failure = None
                with mock.patch.object(packaging, "run", side_effect=lambda argv, **kw: self.package_stage(args, argv, **kw)), \
                     mock.patch.object(packaging, "verify_runtime"), \
                     mock.patch.object(Path, "exists", appear_after_absent_observation):
                    try:
                        packaging.build_package(args)
                    except (OSError, ValueError) as error:
                        failure = error
                self.assertIsNotNone(original_inode, "The real final publication boundary was not reached")
                self.assertEqual(args.output.lstat().st_ino, original_inode,
                                 "Packaging replaced an output that appeared after its absence check")
                self.assertIsNotNone(failure)
                self.assertEqual(args.output.is_symlink(), kind == "dangling-link")
                self.assertFalse(list(root.glob(".runtime-preparing-*")))

    def test_late_leaf_symlink_cannot_redirect_publication(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            args = self.package_args(root, "runtime", False)
            redirected = root / "unrequested target"
            is_symlink = Path.is_symlink
            appeared = False

            def appear_after_link_check(path):
                nonlocal appeared
                if path == args.output and not appeared:
                    appeared = True
                    path.symlink_to(redirected)
                    return False
                return is_symlink(path)

            failure = None
            with mock.patch.object(packaging, "run", side_effect=lambda argv, **kw: self.package_stage(args, argv, **kw)), \
                 mock.patch.object(packaging, "verify_runtime"), \
                 mock.patch.object(Path, "is_symlink", appear_after_link_check):
                try:
                    packaging.build_package(args)
                except (OSError, ValueError) as error:
                    failure = error
            self.assertTrue(appeared)
            self.assertFalse(redirected.exists(), "A late output symlink redirected the package to another path")
            self.assertTrue(args.output.is_symlink())
            self.assertIsNotNone(failure)

    def test_shared_build_cannot_change_an_inflight_frozen_profile(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            first = self.package_args(root, "full", True)
            second = self.package_args(root, "runtime", False)
            second.build_dir = root/'build alias'
            second.build_dir.symlink_to(first.build_dir, target_is_directory=True)
            entered, release = threading.Event(), threading.Event()
            first_errors = []

            def stage(argv, **kwargs):
                if threading.current_thread().name == "kernel-first" and "--build" in argv:
                    entered.set()
                    if not release.wait(5):
                        raise TimeoutError("The first real build boundary was not released")
                return self.package_stage(first, argv, **kwargs)

            def first_package():
                try:
                    packaging.build_package(first)
                except Exception as error:
                    first_errors.append(error)

            with mock.patch.object(packaging, "run", side_effect=stage), mock.patch.object(packaging, "verify_runtime"):
                worker = threading.Thread(target=first_package, name="kernel-first")
                worker.start()
                second_error = None
                try:
                    self.assertTrue(entered.wait(5))
                    with packaging.package_build_lock(root/'independent build'): pass
                    first.config.write_text(profile.canonical_profile({'schemaVersion': 1, 'features': {'executionDiagnostics': False}}))
                    try:
                        packaging.build_package(second)
                    except (OSError, ValueError) as error:
                        second_error = error
                finally:
                    release.set()
                    worker.join(5)
                self.assertFalse(worker.is_alive())
            self.assertIsNotNone(second_error, "A second publisher reconfigured the same live build")
            self.assertFalse(first_errors, first_errors)
            self.assertTrue(profile.load_profile(first.build_dir / "kernel-package-input.json")["features"]["executionDiagnostics"])
            self.assertTrue((first.output / "kernel-package.json").is_file())
            self.assertFalse(second.output.exists())
            # Original owner has returned; the same build may now adopt a new profile.
            with mock.patch.object(packaging, "run", side_effect=lambda argv, **kw: self.package_stage(second, argv, **kw)), \
                 mock.patch.object(packaging, "verify_runtime"):
                packaging.build_package(second)
            self.assertFalse(profile.load_profile(second.build_dir / "kernel-package-input.json")["features"]["executionDiagnostics"])
            self.assertTrue((second.output / "kernel-package.json").is_file())


if __name__ == "__main__":
    unittest.main()
