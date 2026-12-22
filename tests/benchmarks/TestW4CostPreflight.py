#!/usr/bin/env python3
"""Pure W4 admission and direct-sample rejection tests; no cost samples."""

import hashlib
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from W4CostPreflight import ARTIFACTS, TARGET_FLAGS, PreflightError, validate_card


RUNNERS = sys.argv[1:]
sys.argv = sys.argv[:1]


class PreflightTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="tye-w4-preflight-")
        self.addCleanup(self.temporary.cleanup)
        self.build = Path(self.temporary.name)
        cache = self.build / "CMakeCache.txt"
        cache.write_text(
            "CMAKE_BUILD_TYPE:STRING=Release\n"
            "CMAKE_C_FLAGS:STRING=\nCMAKE_CXX_FLAGS:STRING=\n"
            "CMAKE_C_FLAGS_RELEASE:STRING=-O3 -DNDEBUG\n"
            "CMAKE_CXX_FLAGS_RELEASE:STRING=-O3 -DNDEBUG\n"
            "CMAKE_EXE_LINKER_FLAGS:STRING=\nCMAKE_SHARED_LINKER_FLAGS:STRING=\n",
            encoding="utf-8")
        artifacts = {}
        for role in ARTIFACTS:
            relative = Path("bin") / role
            path = self.build / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            payload = ("frozen-" + role).encode()
            path.write_bytes(payload)
            artifacts[role] = {"path": str(relative), "sha256": hashlib.sha256(payload).hexdigest()}
            directory, language = TARGET_FLAGS[role]
            flags = self.build / directory / "flags.make"
            flags.parent.mkdir(parents=True, exist_ok=True)
            flags.write_text(f"{language}_FLAGS = -O3 -DNDEBUG\n"
                             "CXX_DEFINES = -DTYE_W4_O3=1\n", encoding="utf-8")
            (flags.parent / "link.txt").write_text("c++ local.o -o artifact\n", encoding="utf-8")
        self.card = {"schema": "tye.w4.cost-card.v1", "approved": True,
                     "source_revision": "1" * 40, "build_dir": str(self.build),
                     "dirty_entries": [" M docs/existing.md"], "artifacts": artifacts}
        self.state = {"head": "2" * 40, "ancestor": True,
                      "changed_paths": ["docs/ValidationLedger.md"],
                      "dirty_entries": [" M docs/existing.md"]}

    def validate(self, revision=None, dirty=True, committed=None, provided_paths=None, environment=None):
        raw = json.dumps(self.card, sort_keys=True)
        return validate_card(self.card, raw, raw if committed is None else committed,
                             self.state, self.card["source_revision"] if revision is None else revision,
                             dirty, provided_paths=provided_paths,
                             environment={} if environment is None else environment,
                             inspect_dependencies=lambda _: "")

    def test_matching_frozen_card(self):
        result = self.validate()
        self.assertEqual(result["source_revision"], "1" * 40)
        self.assertEqual(set(result["artifacts"]), set(ARTIFACTS))

    def test_fake_revision_and_dirty_reversal(self):
        with self.assertRaisesRegex(PreflightError, "revision"):
            self.validate(revision="3" * 40)
        with self.assertRaisesRegex(PreflightError, "dirty"):
            self.validate(dirty=False)
        self.state["dirty_entries"] = [" M docs/other.md"]
        with self.assertRaisesRegex(PreflightError, "dirty entries"):
            self.validate()

    def test_each_replaced_runner_dso_and_fixture(self):
        for role in ARTIFACTS:
            with self.subTest(role=role):
                path = self.build / self.card["artifacts"][role]["path"]
                original = path.read_bytes()
                path.write_bytes(b"replacement")
                with self.assertRaisesRegex(PreflightError, "artifact hash changed"):
                    self.validate()
                path.write_bytes(original)

    def test_cli_substituted_artifact_path(self):
        substitute = self.build / "bin" / "substitute"
        substitute.write_bytes((self.build / self.card["artifacts"]["mixed_runner"]["path"]).read_bytes())
        for role in ARTIFACTS:
            with self.subTest(role=role):
                with self.assertRaisesRegex(PreflightError, "CLI artifact path differs"):
                    self.validate(provided_paths={role: substitute})

    def test_wrong_build_flags_and_sanitizer(self):
        cache = self.build / "CMakeCache.txt"
        original = cache.read_text(encoding="utf-8")
        for changed in (original.replace("Release\n", "Debug\n", 1),
                        original.replace("-O3 -DNDEBUG", "-O2 -DNDEBUG", 1),
                        original.replace("CMAKE_CXX_FLAGS:STRING=", "CMAKE_CXX_FLAGS:STRING=-fsanitize=thread", 1)):
            cache.write_text(changed, encoding="utf-8")
            with self.assertRaises(PreflightError):
                self.validate()
        cache.write_text(original, encoding="utf-8")
        flags = self.build / TARGET_FLAGS["mixed_runner"][0] / "flags.make"
        flags.write_text("CXX_FLAGS = -O3 -DNDEBUG -fsanitize=address\n"
                         "CXX_DEFINES = -DTYE_W4_O3=1\n", encoding="utf-8")
        with self.assertRaisesRegex(PreflightError, "sanitizer"):
            self.validate()
        flags.write_text("CXX_FLAGS = -O3 -DNDEBUG\n"
                         "CXX_DEFINES = -DTYE_W4_O3=1\n", encoding="utf-8")
        with self.assertRaisesRegex(PreflightError, "environment"):
            self.validate(environment={"TSAN_OPTIONS": "halt_on_error=1"})

    def test_uncommitted_or_unapproved_card_and_changed_code(self):
        with self.assertRaisesRegex(PreflightError, "committed fixture"):
            self.validate(committed="another card")
        self.card["approved"] = False
        with self.assertRaisesRegex(PreflightError, "not independently approved"):
            self.validate()
        self.card["approved"] = True
        self.state["changed_paths"] = ["tests/kernel/LocationSourcePreparationTests.cpp"]
        with self.assertRaisesRegex(PreflightError, "implementation"):
            self.validate()


@unittest.skipUnless(len(RUNNERS) == 2, "requires the two already-built Debug runners")
class DirectSampleRejectTests(unittest.TestCase):
    def test_direct_sample_modes_do_not_start(self):
        with tempfile.TemporaryDirectory(prefix="tye-w4-direct-reject-") as folder:
            revision = "1" * 40
            cases = (
                [RUNNERS[0], "nonexistent-service", "nonexistent-source", "w4-mixed-sample",
                 "parallel", str(Path(folder) / "mixed.json"), revision, "0"],
                [RUNNERS[1], "w4-c1-sample", "zero", "nonexistent-method",
                 str(Path(folder) / "c1.json"), revision, "0"],
            )
            environment = dict(os.environ)
            environment.pop("TYE_W4_COST_ATTESTATION", None)
            for command in cases:
                with self.subTest(runner=command[0]):
                    result = subprocess.run(command, capture_output=True, text=True,
                                            timeout=5, env=environment, check=False)
                    self.assertEqual(result.returncode, 2)
                    self.assertIn("accepted local preflight", result.stderr)
            self.assertEqual(list(Path(folder).iterdir()), [])


if __name__ == "__main__":
    unittest.main()
