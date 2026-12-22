#!/usr/bin/env python3
"""Exercise actual SDL shortcuts, ImGui gestures and project authoring history."""
import argparse
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Stage2EcsScript"))
from CheckNativeAuthoring import NativeDriver


def shortcut(driver, redo=False, command=False):
    modifier = 1024 if command else 64
    scan = 227 if command else 224
    if redo:
        driver.send(5, value=225, modifiers=modifier | 1)
    driver.send(5, value=scan, modifiers=modifier | (1 if redo else 0))
    driver.send(5, value=29, modifiers=modifier | (1 if redo else 0))
    driver.send(6, value=29, modifiers=modifier | (1 if redo else 0))
    driver.send(6, value=scan, modifiers=1 if redo else 0)
    if redo:
        driver.send(6, value=225)


def value(driver, label, expected):
    driver.wait(lambda: any(row[1] == "2" and row[5] == label and row[6] == expected
                           for row in driver.rows()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("host", "start-method", "runtime-config", "project", "evidence"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    for name in ("host", "start_method", "runtime_config", "project"):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    os.environ["TYE_TEST_STAGE2_EDITOR_OPEN_FILE"] = "Source/Assets/Worlds/Default.world"
    os.environ["TYE_TEST_COMPONENT_FIELD_EDITS"] = str(args.evidence / "edits.txt")
    driver = NativeDriver(args, args.evidence, "undo")
    try:
        driver.click(driver.target("Directional Light", 1))
        baseline = driver.target("Intensity", 2)[6]
        changed = "4" if baseline == "3" else "3"
        driver.edit("Intensity", changed, numeric=True)
        driver.click(driver.target("Directional Light", 1))
        shortcut(driver)
        value(driver, "Intensity", baseline)
        shortcut(driver, redo=True)
        value(driver, "Intensity", changed)
        driver.click(driver.target("Runtime identity", 2))
        driver.click(driver.target("Enabled", 2))
        value(driver, "Enabled", "No")
        shortcut(driver, command=True)
        value(driver, "Enabled", "Yes")
        # Changing selection must not retarget undo to a different object.
        driver.click(driver.target("Skybox", 1))
        shortcut(driver, command=True)
        driver.click(driver.target("Directional Light", 1))
        value(driver, "Intensity", baseline)
        # A real multi-frame drag should undo in one key press.
        row = driver.target("Intensity", 2)
        x, y = driver.point(row)
        driver.send(1, (x, y)); driver.send(2, (x, y))
        driver.send(1, (x + 15, y)); driver.send(1, (x + 35, y))
        driver.send(3, (x + 35, y))
        driver.wait(lambda: any(row[5] == "Intensity" and row[6] != baseline for row in driver.rows()))
        driver.click(driver.target("Directional Light", 1))
        shortcut(driver)
        value(driver, "Intensity", baseline)
        (args.evidence / "result.txt").write_text(
            "native Ctrl+Z=ok Cmd+Z=ok redo=ok Boolean=ok selection=ok drag-coalescing=ok\n")
        temporary = driver.request.with_suffix(".tmp")
        temporary.write_text(f"{driver.serial + 1} 9 0 0 0 0 _\n")
        temporary.replace(driver.request)
        driver.process.wait(timeout=10)
        if driver.process.returncode:
            raise RuntimeError("Native Host did not exit cleanly")
        print("native_editor_undo=ok")
    finally:
        driver.close()


if __name__ == "__main__":
    main()
