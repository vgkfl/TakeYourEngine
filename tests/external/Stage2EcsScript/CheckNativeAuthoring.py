#!/usr/bin/env python3
"""Drive real SDL events through production ImGui controls and persist/reopen."""
import os
from pathlib import Path
import subprocess
import time


class NativeDriver:
    def __init__(self, args, evidence, suffix):
        self.evidence = evidence
        self.request = evidence / (suffix + "-request.txt")
        self.ack = evidence / (suffix + "-ack.txt")
        self.targets = evidence / (suffix + "-targets.txt")
        self.simulation_targets = evidence / (suffix + "-simulation-targets.txt")
        self.serial = 0
        self.deadline = time.monotonic() + 90
        self.log = (evidence / (suffix + "-host.log")).open("w")
        env = os.environ.copy()
        env.update(TYE_TEST_EDITOR_POINTER_REQUEST=str(self.request),
                   TYE_TEST_EDITOR_POINTER_ACK=str(self.ack),
                   TYE_TEST_EDITOR_WIDGET_TARGETS=str(self.targets),
                   TYE_TEST_STAGE2_EDITOR_SIMULATION_CLICK_TARGET=str(self.simulation_targets),
                   TYE_PROJECT_SCRIPT_ARCHIVE=str(evidence / "scripts.tyescript"),
                   TYE_TEST_PROJECT_PANEL_TRACE=str(evidence / (suffix + "-workspace.txt")),
                   TYE_EDITOR_LAYOUT_PATH=str(evidence / "layout.ini"),
                   TYE_TEST_STAGE2_EDITOR_LAYOUT_PATH=str(evidence / "layout.ini"))
        if getattr(args, "use_project_archive", False):
            env.pop("TYE_PROJECT_SCRIPT_ARCHIVE", None)
        env.update(getattr(args, "environment", {}))
        self.process = subprocess.Popen([str(args.host), "--start-method", str(args.start_method),
            "--runtime-config", str(args.runtime_config), "--epochs", "1000000000"],
            cwd=getattr(args, "working_directory", args.project), env=env, stdout=self.log, stderr=subprocess.STDOUT)

    def wait(self, predicate):
        while time.monotonic() < self.deadline:
            if self.process.poll() is not None:
                raise RuntimeError("Native Host exited before the workflow completed")
            result = predicate()
            if result:
                return result
            time.sleep(.02)
        raise RuntimeError("Native authoring workflow timed out")

    def rows(self):
        try:
            rows = [row.split("|") for row in self.targets.read_text().splitlines()]
            return [row for row in rows if len(row) == 7]
        except OSError:
            return []

    def observe(self, predicate, seconds=.75):
        until = min(self.deadline, time.monotonic() + seconds)
        while time.monotonic() < until:
            if self.process.poll() is not None:
                raise RuntimeError("Native Host exited before the workflow completed")
            result = predicate()
            if result:
                return result
            time.sleep(.02)
        return None

    def target(self, content, window=None, identity=None):
        def find():
            return next((row for row in self.rows() if row[5] == content and
                (window is None or int(row[1]) == window) and
                (identity is None or int(row[2]) == identity)), None)
        return self.wait(find)

    def send(self, kind, point=(0, 0), value=0, modifiers=0, text="_"):
        if kind == 7 and any(char.isspace() for char in text):
            kind, text = 10, text.encode('utf-8').hex()
        before = max((int(row[0]) for row in self.rows()), default=0)
        self.serial += 1
        temporary = self.request.with_suffix(".tmp")
        temporary.write_text(f"{self.serial} {kind} {point[0]} {point[1]} {value} {modifiers} {text} {getattr(self,'pointer_window',0)}\n")
        temporary.replace(self.request)
        def applied():
            try:
                ack = self.ack.read_text().split()
                return len(ack) == 2 and int(ack[0]) == self.serial and any(
                    int(row[0]) >= before + 4 for row in self.rows())
            except OSError:
                return False
        self.wait(applied)

    @staticmethod
    def point(row):
        return float(row[3]), float(row[4])

    def pointer_target(self, window):
        tab=next((r for r in self.rows() if r[1]==str(window) and r[5]=="Panel tab"),None)
        if tab is None and int(window)==0:
            # Global menus belong to the actual UI host viewport. With an
            # active World it can differ from the launcher's initial window;
            # docked panel chrome already reports that original native ID.
            tab=next((r for r in self.rows() if r[5]=="Panel tab" and r[6].startswith("docked ")),None)
        self.pointer_window=int(tab[6].split()[-1]) if tab and len(tab[6].split())==6 else 0

    def click(self, row):
        self.pointer_target(row[1])
        point = self.point(row)
        self.send(1, point)
        self.pointer_target(row[1])
        self.send(2, point)
        # A real close button may destroy its native viewport on mouse-down.
        # Resolve the surviving viewport again before releasing the button.
        self.pointer_target(row[1])
        self.send(3, point)

    def double_click(self, row):
        self.pointer_target(row[1])
        self.send(11, self.point(row))

    def panel_action(self, action, window):
        self.click(self.target("Panel actions", window))
        self.click(self.target(action, window))

    def drag(self, source, target):
        start, end = self.point(source), self.point(target)
        self.send(1, start); self.send(2, start)
        self.send(1, (start[0] + 12, start[1]))
        self.send(1, end); self.send(1, end); self.send(3, end)

    def select_entity(self, name, inspector_name=None):
        # Acknowledging an injected SDL event is earlier than the project's
        # selection snapshot. Do not click an Inspector from the previous target.
        for _ in range(3):
            self.click(self.target(name, 1))
            if self.observe(lambda: any(r[1] == "2" and r[5] in (name, inspector_name)
                                       for r in self.rows()), 1):
                return
        raise RuntimeError("Inspector did not select entity: " + name)

    def library(self):
        self.target("Window", 0)
        tab = next((r for r in self.rows() if r[5] == "Scripts" and
                    int(r[1]) == 0 and int(r[2]) == 0x13001), None)
        # Prefer an existing tab; otherwise traverse the nested Window/Scripts menu.
        if tab:
            self.click(tab)
        elif not any(r[5] == "Entity Probe" and int(r[1]) == 0x13001 for r in self.rows()):
            # Moving onto a menu can open it when another menu is active; a
            # subsequent click then closes it. Observe the result before retrying.
            group = None
            for _ in range(4):
                self.click(self.target("Window", 0))
                group = next((r for r in self.rows() if r[5] == "Scripts" and
                              r[1] == "0" and r[2] == "0"), None)
                if group:
                    break
            if group is None:
                raise RuntimeError("Window/Scripts menu did not open after real clicks")
            # Hover opens ImGui BeginMenu. Clicking can close it once hover opened it.
            leaf = None
            for _ in range(3):
                self.send(1, self.point(group))
                leaf = self.observe(lambda: next((r for r in self.rows() if
                    r[5] == "Scripts" and r[1] == "0" and int(r[2]) == 0x13001), None))
                if leaf:
                    break
                # A native menu may require a click rather than hover. Check
                # for the opened leaf first so that the click cannot close it.
                self.click(group)
                leaf = self.observe(lambda: next((r for r in self.rows() if
                    r[5] == "Scripts" and r[1] == "0" and int(r[2]) == 0x13001), None))
                if leaf:
                    break
            if leaf is None:
                raise RuntimeError("Scripts submenu did not open after native hover/click")
            self.click(leaf)
            self.wait(lambda: any((r[5] == "Scripts" and int(r[2]) == 0x13001) or
                                 (r[5] == "Entity Probe" and int(r[1]) == 0x13001) for r in self.rows()))
            tab = next((r for r in self.rows() if r[5] == "Scripts" and
                        int(r[1]) == 0 and int(r[2]) == 0x13001), None)
            if tab:
                self.click(tab)
        self.target("Entity Probe", 0x13001)

    def inspector_bottom(self):
        script = next((r for r in self.rows() if r[1]=="2" and r[5]=="Entity Probe" and not r[6]),None)
        if not script:
            nav=next((r for r in self.rows() if r[1]=="2" and r[5] in ("Transform","Skin Mesh Renderer") and not r[6] and r[2]!="6"),None)
            if nav:
                self.send(5,value=225,modifiers=1)
                try:
                    for _ in range(8):
                        self.send(1,self.point(nav));self.send(4,self.point(nav),99)
                        script=next((r for r in self.rows() if r[1]=="2" and r[5]=="Entity Probe" and not r[6]),None)
                        if script:break
                finally:self.send(6,value=225)
        if script:
            self.click(script)
            self.inspector_row("Speed")
        else:
            add=next((r for r in self.rows() if r[1]=="2" and r[5]=="添加组件"),None)
            if add:self.click(add)
            self.inspector_row("Drop script here")

    def execution_bottom(self):
        point = self.inspector_point()
        self.send(1, point); self.send(4, point, 0)

    def inspector_point(self):
        self.pointer_target(2)
        tab = next(r for r in self.rows() if r[1] == "2" and r[5] == "Panel tab")
        _, x, y, width, height, _ = tab[6].split()
        # Scroll the properties child, away from its title bar and bottom footer.
        return float(x) + float(width) * .5, float(y) + float(height) * .6

    def library_row(self, label):
        for direction in (101, 99):
            for _ in range(40):
                rows = [r for r in self.rows() if int(r[1]) == 0x13001]
                target = next((r for r in rows if r[5] == label), None)
                if target:
                    return target
                tab = next(r for r in rows if r[5] == "Panel tab")
                self.pointer_target(0x13001)
                _, x, y, width, height, _ = tab[6].split()
                point = float(x) + float(width) * .5, float(y) + float(height) * .6
                self.send(1, point); self.send(4, point, direction)
                after = [r for r in self.rows() if int(r[1]) == 0x13001]
                if [(r[2], r[4]) for r in after] == [(r[2], r[4]) for r in rows]:
                    break
        raise RuntimeError("Script library row not visible: " + label)

    def inspector_row(self, label, identity=None):
        for direction in (101,99):
            for _ in range(40):
                rows=[r for r in self.rows() if int(r[1])==2 and int(r[2]) not in (0x7fff0001,0x7fff0002)]
                target=next((r for r in rows if r[5]==label and
                    (identity is None or int(r[2])==identity)),None)
                if target:return target
                if rows:
                    point=self.inspector_point();self.send(1,point);self.send(4,point,direction)
                    after=[r for r in self.rows() if int(r[1])==2 and int(r[2]) not in (0x7fff0001,0x7fff0002)]
                    if [(r[2],r[4]) for r in after]==[(r[2],r[4]) for r in rows]:break
        raise RuntimeError("Inspector row not visible: "+label)

    def execution_port(self, label):
        if not getattr(self,"dependency_open",False):
            self.click(self.inspector_row("World依赖配置"));self.dependency_open=True
        choice,port=label.split(": ",1)
        opened=getattr(self,"open_ports",set())
        if port not in opened:
            self.click(self.inspector_row(port));opened.add(port);self.open_ports=opened
        for _ in range(8):
            group=self.inspector_row(port)
            rows=[r for r in self.rows() if int(r[1])==2 and r[5]==choice and float(r[4])>float(group[4])]
            if rows:
                self.click(min(rows,key=lambda r:float(r[4])));return
            point=self.point(group);self.send(1,point);self.send(4,point,99)
        raise RuntimeError("Missing public World port: "+label)

    def capture(self, name):
        # Capture only this test Host's window, never the desktop or other apps.
        script = 'import CoreGraphics; let rows = (CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]] ?? []).filter { ($0[kCGWindowOwnerPID as String] as? Int) == ' + str(self.process.pid) + ' && ($0[kCGWindowLayer as String] as? Int) == 0 }; func area(_ row: [String: Any]) -> Double { let bounds = row[kCGWindowBounds as String] as? [String: Double] ?? [:]; return (bounds["Width"] ?? 0) * (bounds["Height"] ?? 0) }; for item in rows.sorted(by: { area($0) > area($1) }).prefix(8) { print(item[kCGWindowNumber as String] ?? "") }'
        window = subprocess.run(["/usr/bin/swift", "-e", script], capture_output=True, text=True, timeout=10)
        numbers = [n for n in window.stdout.splitlines() if n.isdigit()]
        for index,number in enumerate(numbers):
            target=Path(name) if index==0 else Path(name).with_stem(Path(name).stem+f"-window-{index}")
            capture = subprocess.run(["/usr/sbin/screencapture", "-x", "-l", number,
                            str(self.evidence / target)], capture_output=True, text=True, timeout=10)
            if capture.returncode:
                current = subprocess.run(["/usr/bin/swift", "-e", script],
                    capture_output=True, text=True, check=True, timeout=10)
                # Docking can destroy an auxiliary OS window after enumeration.
                # Only omit that proven-disappeared child, never a live window.
                if index and number not in current.stdout.splitlines():
                    with (self.evidence / "capture-transient.log").open("a") as trace:
                        trace.write(f"{target}: native child {number} disappeared during capture\n")
                    continue
                capture.check_returncode()

    def directory(self, path):
        label = "Directory:" + path
        self.wait(lambda: any(row[5].startswith("Directory:") for row in self.rows()))
        # Source/data folders can push World rows below the tree's viewport;
        # returning from a lower folder must also scroll back toward the root.
        for direction in (140, 60):
            for _ in range(12):
                rows = self.rows()
                if any(row[5] == label for row in rows):break
                row = next(r for r in rows if r[5].startswith("Directory:"))
                before = [(r[5], r[4]) for r in rows if r[5].startswith("Directory:")]
                point = self.point(row)
                self.send(1, point); self.send(4, point, direction)
                if before == [(r[5], r[4]) for r in self.rows() if r[5].startswith("Directory:")]:break
            if any(row[5] == label for row in self.rows()):break
        self.click(self.target(label, 0))

    def edit(self, label, text, numeric=False):
        row = self.inspector_row(label)
        if numeric:
            # ImGui's macOS behavior maps physical Cmd to logical Ctrl.
            self.send(5, value=227, modifiers=1024)
        self.click(row)
        if numeric:
            self.send(6, value=227)
        self.send(5, value=4, modifiers=1024); self.send(6, value=4)  # Cmd+A on macOS
        self.send(7, text=text)
        self.send(5, value=40); self.send(6, value=40)  # Return
        self.wait(lambda: next((r for r in self.rows() if r[5] == label and r[6] == text), None))

    def simulation(self, index, mode):
        def targets():
            try:
                values = self.simulation_targets.read_text().split()
                return values if len(values) == 10 else None
            except OSError:
                return None
        values = self.wait(targets)
        point = float(values[2 + index * 2]), float(values[3 + index * 2])
        self.pointer_window = 0
        self.send(1, point); self.send(2, point); self.send(3, point)
        self.wait(lambda: (row := targets()) and int(row[1]) == mode)

    def script_tick_gate(self):
        def ticks():
            return int(self.inspector_row("Ticks")[6])
        def stable(value):
            before = max(int(row[0]) for row in self.rows())
            self.wait(lambda: max((int(row[0]) for row in self.rows()), default=0) >= before + 12)
            if ticks() != value:
                raise RuntimeError("Ordinary script advanced while paused or stopped")
        self.simulation(1, 1)  # Pause via the real toolbar.
        paused = ticks(); stable(paused)
        self.simulation(3, 1)  # Step must reach this ordinary script exactly once.
        stepped = ticks()
        if stepped != paused + 1:
            raise RuntimeError(f"Single-step advanced script {stepped - paused} times")
        stable(stepped)
        self.simulation(0, 0)
        self.wait(lambda: ticks() > stepped)
        self.simulation(2, 2)
        stopped = ticks(); stable(stopped)
        self.simulation(0, 0)
        self.wait(lambda: ticks() > stopped)
        (self.evidence / "script-tick-gate.txt").write_text(
            f"paused={paused} stepped={stepped} stopped={stopped} resumed={ticks()}\n")

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.process.kill(); self.process.wait(timeout=5)
        self.log.close()
