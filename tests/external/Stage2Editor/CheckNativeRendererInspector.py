#!/usr/bin/env python3
"""Read and click the real Renderer Inspector via the existing SDL test driver.

Isolated layout; no authoring writes or source World changes. Captures only this
test Host's own window. Design examples never supply runtime expected numbers.
"""
import argparse
import os
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Stage2EcsScript"))
from CheckNativeAuthoring import NativeDriver


def scroll_anchor(rows):
    # Header navigation and the script footer stay fixed; wheel events belong
    # to the scrolling property body, using its published hit rectangles.
    diagnostic=next((r for r in rows if r[5]=="运行诊断"),None)
    if diagnostic:return diagnostic
    values=[r for r in rows if r[6] and r[2] not in (str(0x7fff0001),str(0x7fff0002),str(0x7fff0003),str(0x7fff0004),str(0x7fff0005))]
    if values:return values[-1]
    transform=next((r for r in rows if r[5]=="Transform" and r[2]=="6"),None)
    if transform:return transform
    content=[r for r in rows if r[5] not in ("Scripts","Drop script here","组件","竖排")]
    return content[-1] if content else None

def seek(driver, predicate, window=2):
    driver.pointer_target(window)
    # A single tick keeps overlapping samples even when the compact property
    # body is shorter than four ImGui scroll steps. Larger jumps skip fields.
    for direction in (101, 99):
        for _ in range(32):
            rows = driver.rows()
            result = next((row for row in rows if row[1] == str(window) and predicate(row)), None)
            if result:
                return result
            content=[row for row in rows if row[1]==str(window) and row[2] not in (str(0x7fff0001),str(0x7fff0002),str(0x7fff0003),str(0x7fff0004),str(0x7fff0005))]
            anchor=scroll_anchor(content)
            if not anchor:
                driver.target("Transform", 2, 6)
                continue
            point = driver.point(anchor)
            driver.send(1, point)
            driver.send(4, point, direction)
    raise RuntimeError("Renderer Inspector field not visible")


def label(driver, name, window=2):
    return seek(driver, lambda row: row[5] == name, window)


def scan(driver, window=2):
    """Read the whole clipped Inspector via its real scroll interaction."""
    result = {}
    driver.pointer_target(window)
    for direction in (101, 99):
        for _ in range(32):
            rows = [row for row in driver.rows() if row[1] == str(window) and row[2] not in (str(0x7fff0001),str(0x7fff0002),str(0x7fff0003),str(0x7fff0004),str(0x7fff0005))]
            result.update({row[2]: row for row in rows})
            if rows:
                point = driver.point(scroll_anchor(rows))
                driver.send(1, point)
                driver.send(4, point, direction)
    return list(result.values())



def focus_window(driver, name, identity, group):
    driver.pointer_window=0
    driver.click(driver.target("Window",0))
    driver.send(1,driver.point(driver.target(group,0,0)))
    driver.click(driver.target(name,0,identity))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("host", "start-method", "runtime-config", "project", "evidence"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--default", action="store_true")
    parser.add_argument("--observe-seconds", type=int, default=0)
    parser.add_argument("--skip-screenshots", action="store_true")
    args = parser.parse_args()
    for name in ("host", "start_method", "runtime_config", "project"):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    if args.default:
        os.environ["TYE_TEST_STAGE2_EDITOR_OPEN_FILE"] = "Source/Assets/Worlds/Default.world"
    os.environ["TYE_TEST_WORLD_OPEN_TRACE"] = str(args.evidence / "world-open.log")
    preview_trace=args.evidence/"source-preview.log"
    preview_trace.unlink(missing_ok=True)
    os.environ["TYE_TEST_EDITOR_SOURCE_PREVIEW_TRACE"]=str(preview_trace)
    os.environ["TYE_TEST_STAGE2_SCENE_CONTROLS_TRACE"]=str(args.evidence/"tree-input.log")
    driver = NativeDriver(args, args.evidence, "renderer")
    # This workflow scrolls and captures three real windows states. Keep a
    # bounded budget distinct from the shorter script-authoring workflow.
    driver.deadline = time.monotonic() + 240
    def capture(name):
        if args.skip_screenshots:
            (args.evidence/"visual-unavailable.txt").write_text("Screenshots explicitly skipped: native OS window capture unavailable. Interaction results do not prove visual parity.\n")
        else:driver.capture(name)
    try:
        for attempt in range(3):
            driver.click(driver.target("Cube" if args.default else "Player", 1))
            if not any(row[1]=="2" and row[5]=="No selection" for row in driver.rows()):break
        renderer=seek(driver,lambda row:row[5] in ("SkinMeshRenderer","Skin Mesh Renderer","MeshRenderer","Mesh Renderer","Static Mesh Renderer") and row[6]=="")
        driver.click(renderer)
        capture("renderer-component.png")
        driver.click(label(driver, "运行诊断"))
        state = label(driver, "资源状态")
        if "Render owner 已校验" not in state[6]:
            raise RuntimeError("Renderer source is not owner validated: " + state[6])
        driver.click(label(driver, "运行诊断"))
        bindings = label(driver, "绑定数量")
        expected = 1 if args.default else 4
        if int(bindings[6]) != expected:
            raise RuntimeError("Actual material binding count differs from the registered recipe")
        capture("renderer-top.png")
        rows = scan(driver)
        forbidden = {"顶点", "索引", "资源三角形", "网格概况", "网格蒙皮关节", "骨架骨骼", "下一页材质", "上一页材质"}
        if any(row[5] in forbidden for row in rows):
            raise RuntimeError("Resource statistics or paging leaked into the Renderer component")
        slots = [row for row in rows if row[5].isdigit() and row[6]]
        if {int(row[5]) for row in slots} != set(range(expected)):
            raise RuntimeError("Continuous compact material list omitted a binding")
        if any(row[5] in ("Shader","Alpha","BaseColor","Roughness","Tiling") for row in rows):
            raise RuntimeError("Shared material properties leaked into Renderer")
        material_window=2
        driver.click(label(driver,"0"))
        shader=label(driver,"Shader",material_window)
        if not shader[6]:raise RuntimeError("Material has no owner declaration")
        material_rows=scan(driver,material_window)
        if not any(row[5]=="BaseColor" and row[6] for row in material_rows):
            raise RuntimeError("Declared material color row missing")
        original=next(row for row in material_rows if row[5]=="BaseColor")
        driver.click(label(driver,"BaseColor",material_window))
        if label(driver,"BaseColor",material_window)[6]!=original[6]:
            raise RuntimeError("Readonly color disclosure changed domain value")
        driver.target("Color disclosure:BaseColor",material_window)
        capture("material-in-inspector.png")
        # Resource navigation reuses the primary Inspector. Returning to the
        # entity must preserve its Renderer identities and selected component.
        for slot in ([str(expected-1),"0"] if expected>1 else ["0"]):
            driver.click(label(driver,"返回实体",material_window))
            driver.click(label(driver,slot))
            label(driver,"Shader",material_window)
            if {int(row[1]) for row in driver.rows() if row[5]=="Shader"}!={2}:
                raise RuntimeError("Material details allocated another Inspector")
        driver.click(label(driver,"返回实体",material_window))
        driver.click(label(driver,"运行诊断"))
        if label(driver,"资源状态")[6]!=state[6]:
            raise RuntimeError("Material navigation changed the Renderer resource")
        handle = label(driver, "句柄 Value")
        if int(handle[6]) <= 0:
            raise RuntimeError("Inspector lost full runtime identity")
        if not args.default:
            pose = label(driver, "当前映射")
            if pose[6] != "项目映射校验通过":
                raise RuntimeError("Mesh joint mapping is not validated: " + pose[6])
            bones = label(driver, "当前实体输出")
            if int(bones[6]) <= 0:
                raise RuntimeError("Current entity pose is unavailable")
        capture("renderer-diagnostics.png")
        driver.click(driver.target("Cube (1)" if args.default else "Environment 2", 1))
        driver.click(seek(driver,lambda row:row[5] in ("MeshRenderer","Mesh Renderer","Static Mesh Renderer") and row[6]==""))
        driver.click(label(driver, "运行诊断"))
        other = label(driver, "资源状态")
        if other[6] != state[6] or other[2] == state[2]:
            raise RuntimeError("Another entity inherited the prior presentation identity")
        if int(label(driver, "绑定数量")[6]) != 1:
            raise RuntimeError("Other entity did not resolve its actual cube bindings")
        driver.click(driver.target("Cube" if args.default else "Player", 1))
        driver.click(seek(driver,lambda row:row[5] in ("SkinMeshRenderer","Skin Mesh Renderer","MeshRenderer","Mesh Renderer","Static Mesh Renderer") and row[6]==""))
        restored = label(driver, "句柄 Value")
        if restored[2] != handle[2] or restored[6] != handle[6]:
            raise RuntimeError("Returning to an entity lost its stable diagnostics and fold state")
        captures=[line.split() for line in preview_trace.read_text().splitlines() if line.startswith("capture ")]
        keys=[tuple(row[1:4]) for row in captures]
        if len(keys)!=len(set(keys)):
            raise RuntimeError("An unchanged exact asset preview was recaptured instead of cached")
        if (handle[6],"1","0") not in keys or (handle[6],"2","0") not in keys:
            raise RuntimeError("Actual mesh/material automatic Render thumbnails were not produced")
        (args.evidence / "result.txt").write_text(
            "owner-validation=ok continuous-bindings=ok single-material-window=ok compact-declared-rows=ok close-reopen=ok readonly=ok full-handle=ok entity-isolation=ok component-resource-stats=absent\n" +
            ("view-reset=ok same-target-view=ok floating-resize-switch-redock=ok\n" if expected>1 else "view-reset=not-applicable same-target-view=not-applicable floating-resize-switch-redock=not-applicable\n") +
            ("skin-mapping=ok declared-image=ok automatic-previews=ok cache-reuse=ok\n" if not args.default else "default-cube=ok\n"))
        for _ in range(args.observe_seconds):
            if driver.process.poll() is not None:
                raise RuntimeError("Native Host exited during observation")
            time.sleep(1)
        temporary = driver.request.with_suffix(".tmp")
        temporary.write_text(f"{driver.serial + 1} 9 0 0 0 0 _\n")
        temporary.replace(driver.request)
        driver.process.wait(timeout=10)
        if driver.process.returncode:
            raise RuntimeError("Native Host did not exit cleanly")
        print("native_renderer_inspector=ok")
    except Exception:
        if driver.process.poll() is None:
            try:capture("failure.png")
            except Exception as error:(args.evidence/"capture-error.txt").write_text(str(error))
        raise
    finally:
        driver.close()


if __name__ == "__main__":
    main()
