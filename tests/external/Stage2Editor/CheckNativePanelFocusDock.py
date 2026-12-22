#!/usr/bin/env python3
"""Verify single-click panel handoff and deliberate hold-to-undock with SDL input."""
import argparse
import json
import os
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'Stage2EcsScript'))
from CheckNativeAuthoring import NativeDriver
from CheckNativePanelInteraction import geometry, quit_host
from CheckNativeDockTabWheel import LAYOUT


def check_soon(driver, predicate, message, seconds=2):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if driver.process.poll() is not None:
            raise RuntimeError('Host exited during interaction')
        if predicate():
            return
        time.sleep(.02)
    raise RuntimeError(message)


def hierarchy_focused(path):
    try:
        fields = path.read_text().split()
        return len(fields) >= 3 and fields[2] == '1'
    except OSError:
        return False


def check_tabs(driver, result):
    def tab(identity):
        return driver.wait(lambda: next((r for r in driver.rows() if r[5] == 'Dock tab'
            and r[6].endswith('###tye_workspace_' + str(identity))), None))

    for _ in range(2):
        driver.click(tab(1))
        driver.target('Player', 1)
        driver.click(tab(2))
        driver.target('Panel actions', 2)
    result['singleClickTabSelection'] = True
    before = [identity for identity in (1, 2)]
    before.sort(key=lambda identity: float(tab(identity)[3]))
    source, destination = tab(before[0]), tab(before[1])
    start, end = driver.point(source), driver.point(destination)
    driver.pointer_target(source[1])
    driver.send(1, start)
    driver.send(2, start)
    pressed = time.monotonic()
    driver.send(1, end)
    driver.send(3, end)
    elapsed = time.monotonic() - pressed
    if elapsed >= .30:
        raise RuntimeError('Reorder fixture was too slow to prove no hold is needed')
    after = sorted(before, key=lambda identity: float(tab(identity)[3]))
    if after != list(reversed(before)):
        raise RuntimeError('Quick horizontal drag no longer reorders Dock tabs')
    row = driver.target('Panel tab', before[0])
    if not row[6].startswith('docked'):
        raise RuntimeError('Tab reorder unexpectedly undocked the panel')
    result['tabReorderWithoutHold'] = True
    result['reorderSeconds'] = elapsed
    driver.capture('reordered-tabs.png')


def check_undock(driver, result):
    row = driver.target('Panel tab', 2)
    start = driver.point(row)
    end = (250, 175)  # Main toolbar, outside dock targets.
    driver.pointer_target(2)
    driver.send(1, start)
    driver.send(2, start)
    pressed = time.monotonic()
    driver.send(1, end)
    driver.send(3, end)
    elapsed = time.monotonic() - pressed
    if elapsed >= .30:
        raise RuntimeError('Quick-drag fixture was too slow to test the undock delay')
    if geometry(driver)[0] != 'docked':
        raise RuntimeError('Quick tab drag detached the panel without a hold')
    result['quickDragSeconds'] = elapsed
    result['quickDragStaysDocked'] = True
    # A long click alone must not move/detach the panel.
    start = driver.point(driver.target('Panel tab', 2))
    driver.send(1, start)
    driver.send(2, start)
    time.sleep(.42)
    driver.send(3, start)
    if geometry(driver)[0] != 'docked':
        raise RuntimeError('A stationary long press detached the panel')
    result['stationaryHoldStaysDocked'] = True
    driver.send(1, start)
    driver.send(2, start)
    time.sleep(.42)
    driver.send(1, end)
    driver.wait(lambda: geometry(driver)[0] == 'floating' and geometry(driver)[5] != 0)
    driver.pointer_target(2)
    driver.send(1, end)
    driver.send(3, end)
    result['heldDragUndocks'] = True
    before = geometry(driver)
    # Floating windows already detached: moving them stays immediate.
    start = driver.point(driver.target('Panel tab', 2))
    end = (start[0] + 90, start[1] + 10)
    driver.pointer_target(2)
    driver.send(1, start)
    driver.send(2, start)
    driver.send(1, end)
    driver.pointer_target(2)
    driver.send(3, end)
    if abs(geometry(driver)[1] - before[1]) < 60:
        raise RuntimeError('Floating window movement incorrectly requires a hold')
    result['floatingMoveImmediate'] = True
    driver.capture('held-undock.png')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('host', 'start-method', 'runtime-config', 'project', 'evidence'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--focus-only', action='store_true')
    parser.add_argument('--dock-only', action='store_true')
    parser.add_argument('--default-world', action='store_true')
    parser.add_argument('--tabs', action='store_true')
    args = parser.parse_args()
    for name in ('host', 'start_method', 'runtime_config', 'project'):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    os.environ['TYE_TEST_STAGE2_EDITOR_POINTER_TRACE'] = str(args.evidence / 'input-trace.log')
    os.environ['TYE_TEST_STAGE2_EDITOR_WINDOW_ACTION_TRACE'] = str(args.evidence / 'window-actions.log')
    os.environ['TYE_TEST_STAGE2_EDITOR_WINDOW_UI_STATE'] = str(args.evidence / 'focus-state.txt')
    if args.default_world:
        os.environ['TYE_TEST_STAGE2_EDITOR_OPEN_FILE'] = 'Source/Assets/Worlds/Default.world'
    if args.tabs:
        (args.evidence / 'layout.ini').write_text(LAYOUT.replace('995,584', '600,584')
            .replace('280,584', '675,584'))
        os.environ['TYE_TEST_EDITOR_DOCK_TABS'] = '1'
    driver = NativeDriver(args, args.evidence, 'focus-dock')
    driver.deadline = time.monotonic() + 120
    result = {}
    try:
        if args.tabs:
            driver.target('Player', 1)
            check_tabs(driver, result)
            quit_host(driver)
            result['cleanExit'] = True
            return
        if args.dock_only:
            driver.target('Player', 1)
            check_undock(driver, result)
            quit_host(driver)
            result['cleanExit'] = True
            return
        if args.default_world:
            # Let initial native cursor motion settle before the first press;
            # extra motion while held would correctly cancel an entity click.
            initial = driver.target('Directional Light', 1)
            driver.pointer_target(1)
            driver.send(1, driver.point(initial))
            time.sleep(.20)
            driver.click(driver.target('Directional Light', 1))
            driver.click(driver.target('Light', 2))
            for _ in range(4):
                driver.click(driver.target('Directional Light', 1))
                row = driver.inspector_row('Enabled')
                before = row[6]
                driver.click(row)
                check_soon(driver, lambda: any(r[1] == '2' and r[5] == 'Enabled'
                    and r[6] != before for r in driver.rows()),
                    'First checkbox click after Hierarchy focus was lost')
            result['singleClickCheckboxHandoff'] = 'ok'
            driver.click(driver.target('Directional Light', 1))
            row = driver.inspector_row('Intensity')
            driver.click(row)
            driver.send(5, value=4, modifiers=1024)
            driver.send(6, value=4)
            driver.send(7, text='2')
            driver.send(5, value=40)
            driver.send(6, value=40)
            check_soon(driver, lambda: any(r[1] == '2' and r[5] == 'Intensity'
                and r[6] == '2' for r in driver.rows()),
                'Numeric editor lost focus after its first click')
            result['singleClickNumericInputHandoff'] = 'ok'
            driver.capture('checkbox-handoff.png')
            quit_host(driver)
            result['cleanExit'] = True
            return
        driver.target('Player', 1)
        # Both panels stay docked in the very same native window.
        for entity in ('Player', 'Environment 1', 'Player', 'Environment 2', 'Player'):
            driver.click(driver.target(entity, 1))
            check_soon(driver, lambda: hierarchy_focused(args.evidence / 'focus-state.txt'),
                'Hierarchy mouse focus was not published to the workspace')
            driver.panel_action('Lock current target', 2)
            driver.click(driver.target(entity, 1))
            driver.panel_action('Unlock target', 2)
            driver.click(driver.target('Panel actions', 2))
            driver.target('Lock current target', 2)
            driver.send(5, value=41)
            driver.send(6, value=41)
            result.setdefault('singleClickHandoffs', []).append(entity)
        if geometry(driver)[0] != 'docked':
            raise RuntimeError('Focus fixture unexpectedly left the dock')
        driver.click(driver.target('Transform', 2))
        (args.evidence / 'transform-targets.txt').write_text(driver.targets.read_text())
        # A release-triggered control inside the panel's child window must also
        # retain its active press across the domain focus acknowledgement.
        for _ in range(3):
            driver.click(driver.target('Player', 1))
            row = driver.target('Transform', 2, 6)
            driver.click(row)
            check_soon(driver, lambda: not any(r[1] == '2' and r[2] == '7'
                for r in driver.rows()), 'First component collapse click after Hierarchy focus was lost')
            driver.click(driver.target('Player', 1))
            driver.click(driver.target('Transform', 2, 6))
            check_soon(driver, lambda: any(r[1] == '2' and r[2] == '7'
                for r in driver.rows()), 'First component expand click after Hierarchy focus was lost')
        result['singleClickComponentFold'] = 'ok'
        driver.capture('single-click-handoff.png')
        if not args.focus_only:
            check_undock(driver, result)
        quit_host(driver)
        result['cleanExit'] = True
    except Exception:
        if driver.process.poll() is None:
            driver.capture('failure.png')
        raise
    finally:
        (args.evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
        driver.close()
    print('native_panel_focus_dock=ok')


if __name__ == '__main__':
    main()
