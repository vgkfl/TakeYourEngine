#!/usr/bin/env python3
"""Verify builtin Inspector fields through the existing native SDL test driver.

Uses a separate layout and evidence directory; never saves or rewrites the
source project's World. Numeric input reaches production ImGui controls.
"""
import argparse
import os
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Stage2EcsScript"))
from CheckNativeAuthoring import NativeDriver


def enter(driver, label, text):
    row = driver.target(label, 2)
    driver.send(5, value=227, modifiers=1024)  # macOS Cmd maps to ImGui Ctrl
    driver.click(row)
    driver.send(6, value=227)
    driver.send(5, value=4, modifiers=1024)
    driver.send(6, value=4)
    driver.send(7, text=text)
    driver.send(5, value=40)
    driver.send(6, value=40)


def check_playable(driver):
    driver.click(driver.target("Player", 1))
    driver.target("Transform (local)", 2)
    for _ in range(8):
        rows = driver.rows()
        bone = next((row for row in rows if row[1] == "2" and row[5] == "资源状态"), None)
        note = next((row for row in rows if row[1] == "2" and
                     "资产选择、持久绑定与撤销事务尚未接入" in row[5]), None)
        if bone and note:
            if "Render owner 已校验" not in bone[6]:
                raise RuntimeError("Player skin resource has not passed resident owner validation")
            value = bone[6]
            driver.click(bone)
            driver.wait(lambda: any(row[5] == "资源状态" and row[6] == value
                                   for row in driver.rows()))
            return "native playable-resource=ok readonly-explanation=ok\n"
        row = next(row for row in rows if row[1] == "2")
        point = driver.point(row)
        driver.send(1, point)
        driver.send(4, point, 94)
    raise RuntimeError("Player Inspector did not show owner-validated skin resource and read-only explanation")


def check_default(driver, edits):
    driver.click(driver.target("Directional Light", 1))
    driver.edit("Intensity", "3", numeric=True)
    driver.click(driver.target("Enabled", 2))
    driver.wait(lambda: any(row[5] == "Enabled" and row[6] == "No"
                           for row in driver.rows()))
    before = edits.read_text()
    enter(driver, "Intensity", "-1")
    driver.wait(lambda: edits.read_text() != before and
                "result=0 text=-1" in edits.read_text())
    driver.wait(lambda: any(row[5] == "Intensity" and row[6] == "3"
                           for row in driver.rows()))
    driver.click(driver.target("Skybox", 1))
    driver.edit("Exposure", "2", numeric=True)
    enter(driver, "Sky top", "0.25")  # visible last axis of the Vec3 control
    driver.wait(lambda: any(row[5] == "Sky top" and
                           row[6].split(", ")[-1] == "0.25"
                           for row in driver.rows()))
    driver.click(driver.target("Directional Light", 1))
    driver.wait(lambda: any(row[5] == "Intensity" and row[6] == "3"
                           for row in driver.rows()) and
                any(row[5] == "Enabled" and row[6] == "No"
                    for row in driver.rows()))
    return "native scalar=ok Boolean=ok vector=ok invalid-preserved=ok selection-preserved=ok\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("host", "start-method", "runtime-config", "project", "evidence"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--observe-seconds", type=int, choices=range(31), default=0)
    parser.add_argument("--playable", action="store_true")
    args = parser.parse_args()
    for name in ("host", "start_method", "runtime_config", "project"):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    edits = args.evidence / "field-events.log"
    if not args.playable:
        os.environ["TYE_TEST_STAGE2_EDITOR_OPEN_FILE"] = "Source/Assets/Worlds/Default.world"
    os.environ["TYE_TEST_COMPONENT_FIELD_EDITS"] = str(edits)
    driver = NativeDriver(args, args.evidence, "fields")
    try:
        result = check_playable(driver) if args.playable else check_default(driver, edits)
        (args.evidence / "result.txt").write_text(result)
        for _ in range(args.observe_seconds):
            if driver.process.poll() is not None:
                raise RuntimeError("Native Host exited during visual verification")
            time.sleep(1)
        # Quit cannot acknowledge on a subsequent frame: the event stops the
        # pump. Check clean process exit instead of waiting for a frame ACK.
        temporary = driver.request.with_suffix(".tmp")
        temporary.write_text(f"{driver.serial + 1} 9 0 0 0 0 _\n")
        temporary.replace(driver.request)
        driver.process.wait(timeout=10)
        if driver.process.returncode != 0:
            raise RuntimeError("Native Host did not exit cleanly")
        print("native_component_fields=ok")
    finally:
        driver.close()


if __name__ == "__main__":
    main()
