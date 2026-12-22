#!/usr/bin/env python3
"""Verify native panel headers survive old layouts and navigation responds on press."""
import argparse
import json
import os
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'Stage2EcsScript'))
from CheckNativeAuthoring import NativeDriver


def quit_host(driver):
    driver.serial += 1
    temporary = driver.request.with_suffix('.tmp')
    temporary.write_text(f'{driver.serial} 9 0 0 0 0 _\n')
    temporary.replace(driver.request)
    # Test-owned fixtures explicitly discard remaining drafts through the same
    # native confirmation a person uses. Clean projects exit without a dialog.
    until=time.monotonic()+10
    while driver.process.poll() is None and time.monotonic()<until:
        discard=next((row for row in driver.rows() if row[5]=='放弃修改并退出' and row[6]=='ready'),None)
        if discard:
            try:driver.click(discard)
            except RuntimeError:
                # The accepted mouse-up can confirm exit before the usual
                # four later rendering frames. Only a clean real exit counts.
                if driver.process.poll()!=0:raise
            break
        time.sleep(.02)
    driver.process.wait(timeout=10)
    if driver.process.returncode:
        raise RuntimeError('Native Host did not exit cleanly')


def geometry(driver):
    row = driver.target('Panel tab', 2)
    kind, x, y, width, height, native = row[6].split()
    return kind, float(x), float(y), float(width), float(height), int(native)


def drag_to(driver, point):
    row = driver.target('Panel tab', 2)
    driver.pointer_target(2)
    start = driver.point(row)
    driver.send(1, start)
    driver.pointer_target(2)
    driver.send(2, start)
    if row[6].startswith('docked'):
        time.sleep(.42)  # Deliberate hold before extracting a docked panel.
    for x, y in ((start[0] + 18, start[1]), point, point):
        driver.send(1, (x, y))
        driver.pointer_target(2)
    driver.send(3, point)
    driver.wait(lambda: geometry(driver)[0] == 'floating')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('host', 'start-method', 'runtime-config', 'project', 'evidence'):
        parser.add_argument('--' + name, type=Path, required=True)
    args = parser.parse_args()
    for name in ('host', 'start_method', 'runtime_config', 'project'):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    result = {}
    os.environ['TYE_TEST_STAGE2_EDITOR_POINTER_TRACE'] = str(args.evidence / 'input-trace.log')
    driver = NativeDriver(args, args.evidence, 'panels')
    driver.deadline = time.monotonic() + 180
    try:
        driver.click(driver.target('Player', 1))
        driver.target('模型', 2)
        # Tab-like choices must change content while the mouse is still held.
        for name, expected in (('Transform', 'Transform'),
                               ('Skin Mesh Renderer', '模型'),
                               ('Transform', 'Transform')):
            row = driver.target(name, 2)
            driver.pointer_target(2)
            point = driver.point(row)
            driver.send(1, point)
            driver.send(2, point)
            driver.wait(lambda: next((r for r in driver.rows()
                if r[1] == '2' and r[5] == expected and
                (expected != 'Transform' or r[2] == '6')), None))
            result.setdefault('pressedSelections', []).append(name)
            driver.send(3, point)
        driver.target('Transform', 2, 6)
        row = driver.target('竖排', 2)
        point = driver.point(row)
        driver.send(1, point)
        driver.send(2, point)
        driver.wait(lambda: any(r[5] == '模型' and r[1] == '2' for r in driver.rows()))
        if any(r[5] == 'Transform' and r[1] == '2' and r[2] != '6' for r in driver.rows()):
            raise RuntimeError('Stack mode did not respond on press')
        driver.send(3, point)
        result['componentAndModeOnPress'] = 'ok'
        # Ordinary action buttons still support cancelling a press.
        drawer = driver.target('Content drawer', 0)
        driver.pointer_target(0)
        point = driver.point(drawer)
        driver.send(1, point)
        driver.send(2, point)
        if any(r[5] == 'Content drawer body' for r in driver.rows()):
            raise RuntimeError('Ordinary drawer action fired before release')
        outside = (point[0] + 180, point[1] - 50)
        driver.send(1, outside)
        driver.send(3, outside)
        if any(r[5] == 'Content drawer body' for r in driver.rows()):
            raise RuntimeError('Cancelled drawer action still fired')
        driver.click(driver.target('Content drawer', 0))
        driver.target('Content drawer body', 0)
        driver.click(driver.target('Content drawer', 0))
        driver.wait(lambda: not any(r[5] == 'Content drawer body' for r in driver.rows()))
        result['actionReleaseAndCancel'] = 'ok'
        drag_to(driver, (250, 175))  # Above the main dockspace, no docking target.
        first = geometry(driver)
        driver.target('Panel header', 2)
        driver.target('Panel actions', 2)
        drag_to(driver, (360, 185))
        moved = geometry(driver)
        if abs(moved[1] - first[1]) < 60:
            raise RuntimeError('Floating header cannot move the native window')
        row = driver.target('Resize panel', 2)
        driver.pointer_target(2)
        point = driver.point(row)
        driver.send(1, point); driver.send(2, point)
        end = (point[0] + 45, point[1] + 25)
        driver.send(1, end); driver.send(3, end)
        resized = geometry(driver)
        if resized[3] < moved[3] + 25:
            raise RuntimeError('Floating window resizing stopped working')
        driver.capture('floating-header.png')
        result['nativeDragAndResize'] = 'ok'
        quit_host(driver)
    except Exception:
        if driver.process.poll() is None:
            driver.capture('failure.png')
        raise
    finally:
        driver.close()

    # Load an actual saved native-window layout with the former hidden flag.
    layout = args.evidence / 'layout.ini'
    text = layout.read_text()
    section = re.search(r'\[Window\]\[tye_workspace_2\]\n(.*?)(?=\n\[)', text, re.S)
    if not section:
        raise RuntimeError('Missing persisted Inspector layout')
    dock = re.search(r'DockId=(0x[0-9A-Fa-f]+)', section[1])
    if not dock:
        raise RuntimeError('Floating Inspector has no persisted dock node')
    dock_id = dock[1]
    text, count = re.subn(r'(DockNode\s+ID=' + re.escape(dock_id) + r'[^\n]*)',
                         r'\1 HiddenTabBar=1', text, count=1)
    if count != 1:
        raise RuntimeError('Persisted floating dock node missing')
    layout.write_text(text)
    (args.evidence / 'old-hidden-layout.ini').write_text(text)
    driver = NativeDriver(args, args.evidence, 'restore')
    driver.deadline = time.monotonic() + 120
    try:
        driver.target('Player', 1)
        # The first ImGui publication can precede creation of its OS child.
        # Wait for that actual native window before routing the first pointer.
        driver.wait(lambda: geometry(driver)[0] == 'floating' and
            geometry(driver)[5] != 0 and max(int(r[0]) for r in driver.rows()) >= 12)
        driver.target('Panel header', 2)
        driver.target('Panel actions', 2)
        before = geometry(driver)
        row = driver.target('Panel tab', 2)
        drag_to(driver, (driver.point(row)[0] + 85, driver.point(row)[1] + 10))
        after = geometry(driver)
        if abs(after[1] - before[1]) < 60:
            raise RuntimeError('Restored hidden native panel cannot be dragged')
        driver.capture('old-layout-restored.png')
        result['oldHiddenLayoutRestoredAndDraggable'] = 'ok'
        quit_host(driver)
        # Validate the saved repair, not just this session's appearance.
        fixed = layout.read_text()
        node = next(line for line in fixed.splitlines() if 'ID=' + dock_id in line)
        if 'HiddenTabBar=1' in node:
            raise RuntimeError('Hidden header persisted after repair')
        result['repairPersisted'] = 'ok'
    except Exception:
        if driver.process.poll() is None:
            driver.capture('restore-failure.png')
        raise
    finally:
        driver.close()
    (args.evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print('native_panel_interaction=ok')


if __name__ == '__main__':
    main()
