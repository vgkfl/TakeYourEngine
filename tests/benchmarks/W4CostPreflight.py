"""Offline admission for the frozen W4 cost card in tests/fixtures."""

import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path


CARD_BEGIN = "<!-- W4_COST_CARD_V1_BEGIN -->"
CARD_END = "<!-- W4_COST_CARD_V1_END -->"
CARD_PATH = "tests/fixtures/W4CostCard.md"
ARTIFACTS = (
    "mixed_runner", "location_service_fixture", "location_source_fixture",
    "c1_runner", "default_start_method",
)
TARGET_FLAGS = {
    "mixed_runner": ("CMakeFiles/location_source_preparation_tests.dir", "CXX"),
    "location_service_fixture": ("CMakeFiles/location_service_fixture.dir", "CXX"),
    "location_source_fixture": ("CMakeFiles/location_source_fixture.dir", "C"),
    "c1_runner": ("CMakeFiles/host_location_assembly_tests.dir", "CXX"),
    "default_start_method": ("engine/source/Bootstrapper/CMakeFiles/tye_default_start_method_objects.dir", "CXX"),
}
SANITIZER = re.compile(r"-f(?:no-)?sanitize(?:=|\b)|libclang_rt\.(?:asan|tsan|ubsan)|lib(?:asan|tsan|ubsan)\b", re.I)
SHA40 = re.compile(r"[0-9a-f]{40}\Z")
SHA64 = re.compile(r"[0-9a-f]{64}\Z")


class PreflightError(ValueError):
    pass


def _require(condition, message):
    if not condition:
        raise PreflightError(message)


def extract_card(document):
    _require(document.count(CARD_BEGIN) == document.count(CARD_END) == 1,
             "Document must contain exactly one W4 cost card")
    block = document.split(CARD_BEGIN, 1)[1].split(CARD_END, 1)[0].strip()
    _require(block.startswith("```json\n") and block.endswith("\n```"),
             "W4 cost card must be one fenced JSON block")
    return block[len("```json\n"):-len("\n```")].strip()


def _git(repo, *args):
    result = subprocess.run(["git", *args], cwd=repo, capture_output=True, text=True, check=False)
    _require(result.returncode == 0, f"local git {' '.join(args)} failed: {result.stderr.strip()}")
    return result.stdout.rstrip("\n")


def read_git_state(repo, source_revision):
    head = _git(repo, "rev-parse", "HEAD")
    ancestor = subprocess.run(["git", "merge-base", "--is-ancestor", source_revision, "HEAD"],
                              cwd=repo, capture_output=True, check=False).returncode == 0
    changed = _git(repo, "diff", "--name-only", source_revision, "HEAD", "--").splitlines()
    dirty = _git(repo, "-c", "core.quotepath=false", "status", "--porcelain=v1",
                 "--untracked-files=all").splitlines()
    return {"head": head, "ancestor": ancestor, "changed_paths": changed,
            "dirty_entries": sorted(dirty)}


def _metadata_value(path, key):
    _require(path.is_file(), f"missing build metadata: {path}")
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith(key + " = "):
            return line[len(key) + 3:]
        if line.startswith(key + ":") and "=" in line:
            return line.split("=", 1)[1]
    raise PreflightError(f"missing {key} in {path}")


def _release_flags(text, label):
    tokens = shlex.split(text)
    optimizations = [token for token in tokens if re.fullmatch(r"-O(?:[0-3szg]|fast)", token)]
    _require(optimizations and optimizations[-1] == "-O3" and "-DNDEBUG" in tokens,
             f"{label} is not effective -O3 -DNDEBUG")
    _require(not SANITIZER.search(text), f"{label} enables a sanitizer")


def _inspect_binary_dependencies(path):
    if sys.platform != "darwin":
        return ""
    result = subprocess.run(["otool", "-L", str(path)], capture_output=True, text=True, check=False)
    _require(result.returncode == 0, f"otool could not inspect {path}")
    return result.stdout


def validate_card(card, raw_card, committed_card, state, revision, dirty,
                  provided_paths=None, environment=None, inspect_dependencies=None):
    """Validate a card against observed local state; no build or sample is launched."""
    provided_paths = provided_paths or {}
    environment = os.environ if environment is None else environment
    inspect_dependencies = inspect_dependencies or _inspect_binary_dependencies
    _require(raw_card == committed_card, "W4 card differs from committed fixture content")
    _require(card.get("schema") == "tye.w4.cost-card.v1" and card.get("approved") is True,
             "W4 cost card is not independently approved")
    source = card.get("source_revision", "")
    _require(isinstance(source, str) and SHA40.fullmatch(source), "card source revision is invalid")
    _require(revision == source, "CLI revision does not match the frozen card")
    _require(isinstance(state["head"], str) and SHA40.fullmatch(state["head"]), "actual HEAD is invalid")
    _require(state["ancestor"], "card source revision is not an ancestor of local HEAD")
    _require(not [name for name in state["changed_paths"]
                  if name != "HANDOFF.md" and not name.startswith("docs/")],
             "local HEAD changed implementation after card source revision")
    expected_dirty = card.get("dirty_entries")
    _require(isinstance(expected_dirty, list) and all(isinstance(x, str) for x in expected_dirty),
             "card dirty entry list is invalid")
    _require(sorted(expected_dirty) == state["dirty_entries"], "local dirty entries differ from frozen card")
    _require(not [line for line in state["dirty_entries"]
                  if not line[3:].startswith("docs/") and line[3:] != "HANDOFF.md"],
             "implementation worktree is dirty")
    _require(type(dirty) is bool and dirty == bool(expected_dirty), "CLI dirty flag is false provenance")
    _require(not any(environment.get(key) for key in
                     ("ASAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS", "DYLD_INSERT_LIBRARIES")),
             "sanitizer or injected-library environment is active")

    build_name = card.get("build_dir")
    _require(isinstance(build_name, str) and Path(build_name).is_absolute(),
             "card build directory must be absolute")
    build = Path(build_name).resolve(strict=True)
    cache = build / "CMakeCache.txt"
    _require(_metadata_value(cache, "CMAKE_BUILD_TYPE") == "Release", "build is not Release")
    for language in ("C", "CXX"):
        _release_flags(_metadata_value(cache, f"CMAKE_{language}_FLAGS_RELEASE"),
                       f"CMAKE_{language}_FLAGS_RELEASE")
        _require(not SANITIZER.search(_metadata_value(cache, f"CMAKE_{language}_FLAGS")),
                 f"CMAKE_{language}_FLAGS enables a sanitizer")
    for key in ("CMAKE_EXE_LINKER_FLAGS", "CMAKE_SHARED_LINKER_FLAGS"):
        _require(not SANITIZER.search(_metadata_value(cache, key)), f"{key} enables a sanitizer")

    artifacts = card.get("artifacts")
    _require(isinstance(artifacts, dict) and set(artifacts) == set(ARTIFACTS),
             "card must freeze exactly the five W4 binaries")
    resolved = {}
    for role in ARTIFACTS:
        item = artifacts[role]
        _require(isinstance(item, dict) and set(item) == {"path", "sha256"},
                 f"invalid artifact entry: {role}")
        relative, digest = item["path"], item["sha256"]
        _require(isinstance(relative, str) and relative and not Path(relative).is_absolute()
                 and isinstance(digest, str) and SHA64.fullmatch(digest),
                 f"invalid frozen path or digest: {role}")
        path = (build / relative).resolve(strict=True)
        _require(path.is_relative_to(build) and path.is_file(), f"artifact escaped build directory: {role}")
        _require(hashlib.sha256(path.read_bytes()).hexdigest() == digest,
                 f"artifact hash changed: {role}")
        if role in provided_paths:
            _require(Path(provided_paths[role]).resolve(strict=True) == path,
                     f"CLI artifact path differs from card: {role}")
        _require(not SANITIZER.search(inspect_dependencies(path)),
                 f"artifact has sanitizer runtime dependency: {role}")
        target_dir, language = TARGET_FLAGS[role]
        flags = build / target_dir / "flags.make"
        _release_flags(_metadata_value(flags, f"{language}_FLAGS"), f"{role} target flags")
        if role in ("mixed_runner", "c1_runner"):
            _require("-DTYE_W4_O3=1" in shlex.split(_metadata_value(flags, "CXX_DEFINES")),
                     f"{role} lacks the W4 Release compile guard")
        link = build / target_dir / "link.txt"
        _require(link.is_file() and not SANITIZER.search(link.read_text(encoding="utf-8")),
                 f"{role} link command enables a sanitizer")
        resolved[role] = path
    _require(set(provided_paths).issubset(artifacts), "unknown CLI artifact override")
    card_hash = hashlib.sha256(raw_card.encode("utf-8")).hexdigest()
    return {"source_revision": source, "head": state["head"],
            "dirty": dirty, "card_sha256": card_hash, "artifacts": resolved,
            "attestation": f"{source}:{state['head']}:{card_hash}:{int(dirty)}"}


def preflight(repo, revision, dirty, provided_paths=None):
    repo = Path(repo).resolve(strict=True)
    raw = extract_card((repo / CARD_PATH).read_text(encoding="utf-8"))
    committed = extract_card(_git(repo, "show", "HEAD:" + CARD_PATH))
    card = json.loads(raw)
    if card.get("approved") is not True:
        raise PreflightError("W4 cost card is pending; no sampling admitted")
    state = read_git_state(repo, card.get("source_revision", ""))
    return validate_card(card, raw, committed, state, revision, dirty, provided_paths)
