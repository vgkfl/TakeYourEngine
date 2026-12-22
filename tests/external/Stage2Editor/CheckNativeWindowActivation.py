#!/usr/bin/env python3
"""Keep native keyboard focus across hover hints, menus and detached panels."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'Stage2EcsScript'))
from CheckNativeAuthoring import NativeDriver
from CheckNativePanelInteraction import geometry, quit_host


class ActivationDriver(NativeDriver):
    def send(self, kind, point=(0, 0), value=0, modifiers=0, text='_'):
        # The usual fixture raises its target on every pointer event. Only the
        # explicit activate() below may do so in this regression.
        if kind in (1, 2, 3):
            value |= 0x80000000
        super().send(kind, point, value, modifiers, text)

    def activate(self, row):
        self.pointer_target(row[1])
        NativeDriver.send(self, 1, self.point(row))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('host', 'start-method', 'runtime-config', 'project', 'evidence'):
        parser.add_argument('--' + name, type=Path, required=True)
    args = parser.parse_args()
    for name in ('host', 'start_method', 'runtime_config', 'project'):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    state_path = args.evidence / 'native-focus.json'
    os.environ['TYE_TEST_EDITOR_NATIVE_FOCUS_STATE'] = str(state_path)
    os.environ['TYE_TEST_STAGE2_SDL_STARTUP_FOCUS_TRACE'] = str(args.evidence / 'focus-events.log')
    os.environ['TYE_TEST_STAGE2_EDITOR_POINTER_TRACE'] = str(args.evidence / 'pointer-trace.log')
    driver = ActivationDriver(args, args.evidence, 'activation')
    driver.deadline = time.monotonic() + 150
    result, samples = {}, []
    helper = None

    def state():
        return json.loads(state_path.read_text())

    def assert_key(identity, label, duration=.25, tooltip=False):
        until = time.monotonic() + duration
        found_hint = False
        while time.monotonic() < until:
            snapshot = state()
            snapshot['phase'] = label
            samples.append(snapshot)
            if not snapshot['appActive'] or snapshot['keyboardId'] != identity or not any(
                    w['id'] == identity and w['key'] for w in snapshot['windows']):
                raise RuntimeError('Native keyboard focus changed during ' + label)
            found_hint |= any(w['visible'] and not w['focusable'] for w in snapshot['windows'])
            time.sleep(.02)
        if tooltip and not found_hint:
            raise RuntimeError('Hover did not actually display a native tooltip: ' + label)

    try:
        player = driver.target('Player', 1)
        driver.activate(player)
        driver.click(player)
        driver.target('模型', 2)
        main_id = state()['mainId']
        # Move to, linger on, and leave the real panel chrome hint repeatedly.
        for iteration in range(3):
            row = driver.target('Panel actions', 2)
            driver.pointer_target(2)
            driver.send(1, driver.point(row))
            assert_key(main_id, 'main-hover-' + str(iteration), .75, tooltip=True)
            if iteration == 0:
                driver.capture('main-tooltip-active.png')
            driver.send(1, (800, 500))
            assert_key(main_id, 'main-leave-' + str(iteration))
        result['mainTooltipAppearanceAndDismissal'] = True
        # The first action after hovering works without native reactivation.
        driver.panel_action('Lock current target', 2)
        driver.panel_action('Unlock target', 2)
        driver.click(driver.target('Environment 1', 1))
        driver.click(driver.target('Player', 1))
        driver.click(driver.target('Transform', 2))
        driver.target('Transform', 2, 6)
        assert_key(main_id, 'first-actions-after-hover')
        result['firstClickAfterHover'] = True
        for point in ((1080, 240), (1200, 300), (1020, 400), (1290, 620), (800, 500)) * 3:
            driver.send(1, point)
            assert_key(main_id, 'pointer-sweep', .05)
        result['pointerSweep'] = True
        # A real menu may take keyboard focus. Escape must return it normally.
        driver.click(driver.target('Window', 0))
        driver.target('Scripts', 0, 0)
        driver.send(5, value=41)
        driver.send(6, value=41)
        driver.send(1, (800, 500))
        assert_key(main_id, 'menu-dismissed')
        result['menuDismissal'] = True
        # Extract using the deliberate Dock hold. It must become focusable
        # again after the temporary NoInputs drag state ends.
        tab = driver.target('Panel tab', 2)
        start, end = driver.point(tab), (250, 175)
        driver.pointer_target(2)
        driver.send(1, start)
        driver.send(2, start)
        time.sleep(.42)
        driver.send(1, end)
        native_id = driver.wait(
            lambda: (current := geometry(driver))[0] == 'floating' and current[5])
        snapshot = state()
        windows = {w['id']: w for w in snapshot['windows']}
        if windows[native_id]['level'] <= windows[main_id]['level']:
            raise RuntimeError('Detached panel was behind its source while the mouse was held')
        assert_key(main_id, 'focus-while-detaching')
        driver.pointer_target(2)
        driver.send(1, end)
        driver.send(3, end)
        driver.wait(lambda: any(w['id'] == native_id and w['focusable'] for w in state()['windows']))
        snapshot = state()
        windows = {w['id']: w for w in snapshot['windows']}
        if windows[native_id]['level'] != windows[main_id]['level']:
            raise RuntimeError('Detached panel kept its temporary front level after release')
        result['frontDuringDetach'] = True
        driver.activate(driver.target('Panel tab', 2))
        driver.click(driver.target('Transform', 2, 6))
        driver.click(driver.target('Transform', 2, 6))
        row = driver.target('Panel actions', 2)
        driver.send(1, driver.point(row))
        assert_key(native_id, 'floating-tooltip', .75, tooltip=True)
        driver.capture('floating-tooltip-active.png')
        tab = driver.target('Panel tab', 2)
        driver.send(1, driver.point(tab))
        before = geometry(driver)
        driver.send(2, driver.point(tab))
        moved = (float(tab[3]) + 80, float(tab[4]) + 15)
        driver.send(1, moved)
        assert_key(native_id, 'floating-during-move')
        driver.pointer_target(2)
        driver.send(3, moved)
        if abs(geometry(driver)[1] - before[1]) < 50:
            raise RuntimeError('Floating native panel did not move')
        assert_key(native_id, 'floating-after-move')
        result['floatingTooltipAndMove'] = True
        driver.activate(driver.target('Window', 0))
        assert_key(main_id, 'intentional-main-activation')
        # An owned AppKit helper deliberately activates another application.
        # This catches a workaround that raises the Editor every frame.
        helper_source = args.evidence / 'focus-probe.swift'
        helper_source.write_text('''import AppKit
let app = NSApplication.shared
app.setActivationPolicy(.regular)
let window = NSWindow(contentRect: NSRect(x: 50, y: 50, width: 240, height: 100),
    styleMask: [.titled, .closable], backing: .buffered, defer: false)
window.title = "TYE focus regression probe"
window.makeKeyAndOrderFront(nil)
app.activate(ignoringOtherApps: true)
Timer.scheduledTimer(withTimeInterval: 2.0, repeats: false) { _ in app.terminate(nil) }
app.run()
''')
        helper = subprocess.Popen(['/usr/bin/swift', str(helper_source)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        driver.wait(lambda: not state()['appActive'])
        until = time.monotonic() + .7
        while time.monotonic() < until:
            snapshot = state()
            snapshot['phase'] = 'other-application-active'
            samples.append(snapshot)
            if snapshot['appActive'] or snapshot['mainKey'] or snapshot['keyboardId']:
                raise RuntimeError('Editor took focus back from the other application')
            time.sleep(.02)
        helper.wait(timeout=10)
        if helper.returncode:
            raise RuntimeError('AppKit focus probe did not exit cleanly')
        driver.activate(driver.target('Window', 0))
        assert_key(main_id, 'explicit-reactivation')
        result['intentionalApplicationSwitch'] = True
        quit_host(driver)
        result['cleanExit'] = True
    except Exception as error:
        result['error'] = str(error)
        if driver.process.poll() is None:
            driver.capture('failure.png')
        raise
    finally:
        if helper and helper.poll() is None:
            helper.terminate()
            helper.wait(timeout=5)
        (args.evidence / 'focus-samples.json').write_text(json.dumps(samples, indent=2) + '\n')
        (args.evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
        driver.close()
    print('native_window_activation=ok')


if __name__ == '__main__':
    main()
