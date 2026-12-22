#!/usr/bin/env python3
"""Exercise World selection, bidirectional locks and component views in native ImGui."""
import argparse
from pathlib import Path
import sys
import time

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"Stage2EcsScript"))
from CheckNativeAuthoring import NativeDriver
from CheckNativeRendererInspector import label, scan, seek


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ("host","start-method","runtime-config","project","evidence"):
        parser.add_argument("--"+name,type=Path,required=True)
    parser.add_argument("--skip-screenshots",action="store_true")
    args=parser.parse_args()
    for name in ("host","start_method","runtime_config","project"):
        setattr(args,name,getattr(args,name).resolve(strict=True))
    args.evidence=args.evidence.resolve();args.evidence.mkdir(parents=True,exist_ok=True)
    driver=NativeDriver(args,args.evidence,"workbench")
    driver.deadline=time.monotonic()+240
    try:
        driver.target("Content drawer",0)
        driver.wait(lambda:not any(r[5]=="Content drawer body" for r in driver.rows()))
        driver.click(driver.target("Content drawer",0))
        if driver.target("Content drawer body",0)[6]!="embedded":
            raise RuntimeError("Content drawer detached from the main viewport")
        driver.wait(lambda:any(r[5].startswith("Directory:") for r in driver.rows()))
        if not args.skip_screenshots:driver.capture("content-drawer.png")
        driver.click(driver.target("Output Log drawer",0))
        if driver.target("Output Log drawer body",0)[6]!="embedded":
            raise RuntimeError("Output Log drawer detached from the main viewport")
        driver.wait(lambda:not any(r[5]=="Content drawer body" for r in driver.rows()))
        if not args.skip_screenshots:driver.capture("output-log-drawer.png")
        world=driver.wait(lambda:next((r for r in driver.rows() if r[1]=="1" and
            r[2]==str(0x10010) and not r[5].startswith("Fold:")),None))
        driver.click(world)
        label(driver,"命令集合")
        driver.wait(lambda:not any(r[5]=="Output Log drawer body" for r in driver.rows()))
        if int(label(driver,"集合大小")[6])<=0:
            raise RuntimeError("Selected World has no actual copied commands")
        driver.click(label(driver,"控制层实例"))
        rows=scan(driver)
        if not any(r[5]=="类型身份" and int(r[6])>0 for r in rows):
            raise RuntimeError("Actual control instance identity is missing")
        if any(r[5].startswith(("Next commands","Previous commands","Next controls","Previous controls")) for r in rows):
            raise RuntimeError("World collections still require page switching")
        if not args.skip_screenshots:driver.capture("world-collections.png")
        driver.panel_action("Lock current target", 2)
        driver.click(driver.target("Player",1))
        label(driver,"命令集合")
        driver.panel_action("Unlock target", 2)
        driver.click(seek(driver,lambda row:row[5] in ("SkinMeshRenderer","Skin Mesh Renderer") and row[6]==""))
        label(driver,"Skin Mesh Renderer")
        driver.panel_action("Lock current target", 2)
        driver.click(world)
        label(driver,"Skin Mesh Renderer")
        driver.panel_action("Unlock target", 2)
        label(driver,"命令集合")
        # The root triangle changes only visibility, preserving World selection.
        driver.click(driver.target("Fold:"+world[5],1))
        driver.wait(lambda:not any(r[1]=="1" and r[5]=="Player" for r in driver.rows()))
        label(driver,"命令集合")
        driver.click(driver.target("Fold:"+world[5],1))
        driver.click(driver.target("Player",1))
        driver.click(label(driver,"组件"))
        driver.click(label(driver,"Transform"))
        seek(driver,lambda r:r[5]=="Transform" and r[2]=="6")
        rows=scan(driver)
        if any(r[5]=="资源状态" for r in rows):
            raise RuntimeError("Component focus still displays another component's properties")
        renderer=seek(driver,lambda r:r[5] in ("SkinMeshRenderer","Skin Mesh Renderer") and r[6]=="")
        driver.click(renderer)
        driver.click(label(driver,"运行诊断"))
        label(driver,"资源状态")
        driver.click(label(driver,"竖排"))
        rows=scan(driver)
        if not any(r[5]=="Transform" and r[2]=="6" for r in rows) or not any(r[5]=="资源状态" for r in rows):
            raise RuntimeError("Stack mode did not restore the continuous component bodies")
        if any(r[5]=="Transform" and r[2]!="6" for r in rows):
            raise RuntimeError("Stack mode retained its component navigation buttons")
        if not args.skip_screenshots:driver.capture("entity-stacked.png")
        else:(args.evidence/"visual-unavailable.txt").write_text("OS window capture unavailable; interaction results do not prove visual parity.\n")
        (args.evidence/"result.txt").write_text("content-drawer=ok log-drawer=ok outside-dismiss=ok world-selection=ok controls=ok world-lock=ok entity-lock=ok root-fold=ok component-focus=ok stack=ok\n")
        temporary=driver.request.with_suffix(".tmp")
        temporary.write_text(f"{driver.serial+1} 9 0 0 0 0 _\n");temporary.replace(driver.request)
        driver.process.wait(timeout=10)
        if driver.process.returncode:raise RuntimeError("Native Host did not exit cleanly")
        print("native_workbench_layout=ok")
    finally:
        driver.close()


if __name__=="__main__":main()
