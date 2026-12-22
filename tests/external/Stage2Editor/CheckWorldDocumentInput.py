"""Exercise file selection and World documents through hidden native SDL input."""
import json
import os
from pathlib import Path
import subprocess
import sys
import time
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'Stage2EcsScript'))
from CheckNativeAuthoring import NativeDriver
from CheckNativePanelInteraction import quit_host


def check_side_splitter(driver):
    """Both sides of the thin divider must resize the two tool panes together."""
    def widths():
        return [float(driver.target('Panel tab', pane)[6].split()[3]) for pane in (1, 2, 3)]

    driver.pointer_target(0)
    before = widths()
    for offset, delta in ((-2, -40), (2, 40)):
        divider = driver.target('World side splitter', 0)
        x, y = driver.point(divider)
        start = [*divider[:3], x + offset, y]
        driver.drag(start, [*divider[:3], x + offset + delta, y])
        after = widths()
        changes = [a - b for a, b in zip(after, before)]
        if any(abs(change - expected) > 2 for change, expected in zip(changes, (-delta, -delta, delta))):
            raise RuntimeError(f'World divider drag {delta} from offset {offset} resized panes by {changes}')
        before = after


def check_documents(project, host, evidence):
    evidence.mkdir(parents=True, exist_ok=True)
    trace = evidence / 'viewports.log'
    native = evidence / 'native.json'
    opening = os.environ.pop('TYE_TEST_STAGE2_EDITOR_OPEN_FILE', None)
    args = SimpleNamespace(project=project, host=host,
        start_method=host.parent / 'start_methods/tye_default_start_method.dylib',
        runtime_config=project / '.tye/runtime.json',
        environment={'TYE_SILENT_STARTUP': '1', 'TYE_TEST_WINDOW_POINTER_PUMP': '1',
            'TYE_TEST_STAGE2_EDITOR_UI_TRACE': str(trace),
            'TYE_TEST_EDITOR_NATIVE_FOCUS_STATE': str(native),
            'TYE_TEST_WORLD_OPEN_TRACE': str(evidence / 'open.log')})
    driver = NativeDriver(args, evidence, 'documents')
    driver.deadline = time.monotonic() + 55
    first = 'Source/Assets/Worlds/Default.world'
    second = 'Source/Assets/Worlds/Secondary.world'

    def world():
        try:
            row = trace.read_text().splitlines()[-1].split()
            return (int(row[2]), int(row[3])) if row[4] == '1' and row[6] == '1' else None
        except (OSError, IndexError, ValueError):
            return None

    def double_click(path):
        # Clicking a document tab dismisses the content drawer by design.
        if not any(row[5] == 'ProjectFile:' + path for row in driver.rows()):
            driver.click(driver.target('Content drawer', 0))
        time.sleep(.35)
        for _ in range(2):
            driver.click(driver.target('ProjectFile:' + path, 0))

    try:
        driver.click(driver.target('Content drawer', 0))
        for directory in ('Source', 'Source/Assets', 'Source/Assets/Worlds'):
            driver.directory(directory)
        driver.click(driver.target('ProjectFile:' + first, 0))
        driver.target('File details:' + first, 0)
        if any(row[5].startswith('World document:') for row in driver.rows()):
            raise RuntimeError('Single-click selected a file and opened a World')
        double_click(first)
        driver.target('World document:' + first, 0)
        first_world = driver.wait(world)
        driver.click(driver.target('ProjectFile:' + second, 0))
        driver.target('File details:' + second, 2)
        double_click(second)
        driver.target('World document:' + second, 0)
        second_world = driver.wait(lambda: (current := world()) and current != first_world and current)
        tabs = [row for row in driver.rows() if row[5].startswith('World document:')]
        if len(tabs) != 2:
            raise RuntimeError('Different World files did not retain two document tabs')
        driver.click(driver.target('World tab:' + first, 0))
        driver.wait(lambda: world() == first_world)
        double_click(first)
        driver.wait(lambda: world() == first_world)
        tabs = [row for row in driver.rows() if row[5].startswith('World document:')]
        if len(tabs) != 2 or first_world == second_world:
            raise RuntimeError('Repeated double-click duplicated a document or reused the wrong World')
        driver.click(driver.target('World tab:' + first, 0))
        driver.wait(lambda: not any(row[5] == 'Content drawer body' for row in driver.rows()))
        check_side_splitter(driver)
        state = json.loads(native.read_text())
        if state['appActive'] or any(window['visible'] for window in state['windows']):
            raise RuntimeError('World document input regression disturbed the desktop')
        quit_host(driver)
        print('World document input: file details, double-click, two Worlds, switching, deduplication and silent exit=ok')
    finally:
        if driver.process.poll() is None:
            driver.process.terminate()
            try:
                driver.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                driver.process.kill()
                driver.process.wait()
        driver.log.close()
        if opening is not None:
            os.environ['TYE_TEST_STAGE2_EDITOR_OPEN_FILE'] = opening
