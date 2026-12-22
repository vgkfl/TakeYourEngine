#!/usr/bin/env python3
"""Scroll clipped real Dock tabs using SDL wheel events, with an isolated layout."""
import argparse
import json
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Stage2EcsScript"))
from CheckNativeAuthoring import NativeDriver


# Real project panels in a narrow dock. This seeds only test layout;
# navigation, scrolling and selection below go through production SDL events.
LAYOUT = """[Window][tye_world_view]
Pos=0,108
Size=995,584
Collapsed=0
DockId=0x00000001,0

[Window][tye_game_view]
Collapsed=0
DockId=0x00000001,1

[Window][tye_workspace_1]
Collapsed=0
DockId=0x00000004,0

[Window][tye_workspace_2]
Collapsed=0
DockId=0x00000004,1

[Window][tye_workspace_98305]
Collapsed=0
DockId=0x00000004,2

[Window][tye_workspace_77825]
Collapsed=0
DockId=0x00000004,3

[Window][##editor-dock-host]
Pos=0,108
Size=1280,584
Collapsed=0

[Docking][Data]
DockSpace ID=0xEECE0C4A Window=0xA59A0534 Pos=116,225 Size=1280,584 Split=X
  DockNode ID=0x00000001 Parent=0xEECE0C4A SizeRef=995,584 CentralNode=1 HiddenTabBar=1
  DockNode ID=0x00000004 Parent=0xEECE0C4A SizeRef=280,584
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("host", "start-method", "runtime-config", "project", "evidence"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    for name in ("host", "start_method", "runtime_config", "project"):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    (args.evidence / "layout.ini").write_text(LAYOUT)
    os.environ["TYE_TEST_EDITOR_DOCK_TABS"] = "1"
    driver = NativeDriver(args, args.evidence, "dock-wheel")

    def state():
        return driver.target("Dock tab scroll", 0x13001)

    def scroll(value):
        row = state()
        driver.pointer_target(0x13001)
        driver.send(4, driver.point(row), value)

    def offset():
        return float(state()[6].split()[0])

    def visible_tabs():
        return {r[6]: driver.point(r) for r in driver.rows()
                if r[1] == str(0x13001) and r[5] == "Dock tab"}

    try:
        driver.library()
        driver.wait(lambda: state()[6].split()[2] == "1")
        scroll(140)
        driver.wait(lambda: offset() == 0)
        driver.wait(lambda: float(state()[6].split()[1]) == 0)
        left = visible_tabs()
        driver.capture("tabs-left.png")
        scroll(99)
        driver.wait(lambda: offset() > 0)
        driver.target("Entity Probe", 0x13001)  # Wheel does not select tabs.
        scroll(60)
        right_offset = offset()
        driver.wait(lambda: abs(float(state()[6].split()[1]) - right_offset) < .1)
        right = visible_tabs()
        if left == right:
            raise RuntimeError("Clipped tabs did not become visible")
        driver.capture("tabs-right.png")
        scroll(60)
        if abs(offset() - right_offset) > .1:
            raise RuntimeError("Dock wheel exceeded the right bound")
        # A wheel over panel content must not scroll its tab strip.
        row = driver.target("Entity Probe", 0x13001)
        driver.send(4, driver.point(row), 101)
        if abs(offset() - right_offset) > .1:
            raise RuntimeError("Panel content wheel scrolled Dock tabs")
        scroll(140)
        driver.wait(lambda: offset() == 0)
        driver.wait(lambda: float(state()[6].split()[1]) == 0)
        # Click a newly revealed real tab, rather than use a selection shortcut.
        tab = driver.wait(lambda: next((r for r in driver.rows()
            if r[1] == str(0x13001) and r[5] == "Dock tab" and
            r[6].endswith("###tye_workspace_1")), None))
        driver.click(tab)
        driver.target("Player", 1)
        driver.capture("revealed-tab-selected.png")
        result = {
            "verticalWheel": "ok", "bothBounds": "ok",
            "selectionPreservedWhileScrolling": "ok", "contentIsolation": "ok",
            "revealedTabClick": "ok", "left": left,
            "right": right, "rightOffset": right_offset,
        }
        # Quit intentionally ends frame publication; do not wait for four
        # additional UI frames as the ordinary input helper does.
        temporary = driver.request.with_suffix(".tmp")
        temporary.write_text(f"{driver.serial + 1} 9 0 0 0 0 _\n")
        temporary.replace(driver.request)
        driver.process.wait(timeout=10)
        if driver.process.returncode:
            raise RuntimeError("Native Host did not exit cleanly")
        result["cleanExit"] = "ok"
        (args.evidence / "result.json").write_text(
            json.dumps(result, ensure_ascii=False, indent=2) + "\n")
        print("native_dock_tab_wheel=ok")
    except Exception:
        if driver.process.poll() is None:
            driver.capture("failure.png")
        raise
    finally:
        driver.close()


if __name__ == "__main__":
    main()
