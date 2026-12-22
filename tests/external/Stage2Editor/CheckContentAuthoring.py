"""Exercise the Static content author through real hidden SDL/ImGui input."""
import json
import copy
import shutil
import os
from pathlib import Path
import subprocess
import sys
import time
import tempfile
import uuid
import struct
import zlib
from types import SimpleNamespace

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'Stage2EcsScript'))
from CheckNativeAuthoring import NativeDriver
from CheckNativePanelInteraction import quit_host


def source_author_row(driver,label):
    for direction in (101,99):
        for _ in range(120):
            row=next((row for row in driver.rows() if row[5]==label),None)
            if row:return row
            before=[(row[2],row[4]) for row in driver.rows() if row[1]=='1']
            if any(row[1]=='2' and row[5]=='Panel tab' for row in driver.rows()):point=driver.inspector_point()
            else:
                # A project-only Inspector has no World panel chrome. Scroll
                # the visible source author child in its actual main window.
                rows=[row for row in driver.rows() if row[1]=='1']
                if not rows:
                    driver.wait(lambda:any(row[1]=='1' for row in driver.rows()))
                    continue
                driver.pointer_target(1)
                point=(max(float(row[3]) for row in rows),sum(float(row[4]) for row in rows)/len(rows))
            driver.send(1,point);driver.send(4,point,direction)
            after=[(row[2],row[4]) for row in driver.rows() if row[1]=='1']
            if before==after:break
    raise RuntimeError('Source author row not visible: '+label)


def settled_source_author_row(driver,label):
    row=source_author_row(driver,label);observed=(row[2],row[3],row[4]);frame=int(row[0])
    def settled():
        nonlocal observed,frame
        row=next((row for row in driver.rows() if row[5]==label),None)
        if not row:return None
        current=(row[2],row[3],row[4])
        if current!=observed:observed=current;frame=int(row[0]);return None
        return row if int(row[0])>=frame+12 else None
    return driver.wait(settled)


def edit_source_author(driver,label,value):
    driver.click(settled_source_author_row(driver,label))
    driver.send(5,value=4,modifiers=1024);driver.send(6,value=4)
    driver.send(7,text=value);driver.send(5,value=40);driver.send(6,value=40)
    driver.wait(lambda:any(row[5]==label and row[6]==value for row in driver.rows()))


def hierarchy_author_row(driver,label):
    driver.wait(lambda:any(row[1]=='1' and row[5]=='Panel tab' for row in driver.rows()))
    def settled(row):
        observed=(row[2],row[3],row[4]);first=int(row[0])
        def current():
            nonlocal observed,first
            value=next((item for item in driver.rows() if item[1]=='1' and item[5]==label),None)
            if not value:return None
            point=(value[2],value[3],value[4])
            if point!=observed:observed=point;first=int(value[0]);return None
            return value if int(value[0])>=first+12 else None
        return driver.wait(current)
    for direction in (101,99):
        for attempt in range(100):
            rows=[row for row in driver.rows() if row[1]=='1']
            row=next((row for row in rows if row[5]==label),None)
            before=[(row[2],row[4]) for row in rows]
            tab=next(row for row in rows if row[5]=='Panel tab')
            _,x,y,width,height,_=tab[6].split();driver.pointer_target(1)
            if row:
                center=float(row[4]);top=float(y)+70;bottom=float(y)+float(height)-60
                if top<=center<=bottom or attempt>=2:return settled(row)
                point=(float(x)+float(width)*.5,float(y)+float(height)*.65)
                driver.send(1,point);driver.send(4,point,99 if center>bottom else 101)
                if before==[(item[2],item[4]) for item in driver.rows() if item[1]=='1']:return settled(row)
                continue
            point=(float(x)+float(width)*.5,float(y)+float(height)*.65)
            driver.send(1,point);driver.send(4,point,direction)
            if before==[(row[2],row[4]) for row in driver.rows() if row[1]=='1']:break
    raise RuntimeError('Hierarchy author row not visible: '+label)


def check_active_content_project(project,host,evidence,prepare,trace_variable,expected):
    """Run an independently staged real project and restore its launch choice."""
    evidence.mkdir(parents=True,exist_ok=True)
    manifest=json.loads((project/'.tye/project.json').read_text())
    profile=project/manifest['defaultLaunchProfile'];original=profile.read_bytes()
    trace=evidence/'startup-content.log'
    try:
        settings=json.loads(original)
        next(row for row in settings['worlds'] if row['key']=='main')['startActive']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n');prepare()
        result=subprocess.run([str(host),'--runtime-config',str(project/'.tye/runtime.json'),'--epochs','8'],
            capture_output=True,text=True,timeout=60,env=dict(os.environ,TYE_SILENT_STARTUP='1',**{trace_variable:str(trace)}))
        output=result.stdout+result.stderr;(evidence/'startup-host.log').write_text(output)
        assert result.returncode==0,output
        assert trace.exists() and expected in trace.read_text(),output
    finally:
        profile.write_bytes(original);prepare()
    print(f'{project.name}: paired independent build, authored startup, eight epochs and exit=ok')


def check_playback_isolation(project,host,evidence,script_isolation=False):
    """Use the real toolbar to run and retire two independent play Worlds."""
    evidence.mkdir(parents=True,exist_ok=True)
    trace=evidence/'playback.log';views=evidence/'views.log';values=evidence/'content-values.log'
    manifest=json.loads((project/'.tye/project.json').read_text())
    settings=json.loads((project/manifest['defaultLaunchProfile']).read_text())
    assets=project/settings['resources']['assetRoot']
    trace_variable='TYE_TEST_DEFAULT_WORLD_CONTENT_TRACE'
    simulation=evidence/'simulation.log';inspector=evidence/'inspector.log'
    originals={path:path.read_bytes() for path in assets.rglob('*') if path.is_file() and
        (path.suffix in ('.world','.scene','.prefab') or path.name.endswith('.tyemeta'))}
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1',
            'TYE_TEST_PLAYBACK_WORLD_TRACE':str(trace),'TYE_TEST_STAGE2_EDITOR_UI_TRACE':str(views),
            trace_variable:str(values),'TYE_TEST_PLAYBACK_SIMULATION_TRACE':str(simulation),
            'TYE_TEST_STAGE2_INSPECTOR_INPUT_STATE':str(inspector)})
    script_trace=evidence/'script-hosts.log'
    if script_isolation:
        args.environment['TYE_TEST_WORLD_HOST_TRACE']=str(script_trace)
    driver=NativeDriver(args,evidence,'playback');driver.deadline=time.monotonic()+100
    def selected():
        try:
            row=views.read_text().splitlines()[-1].split()
            return int(row[2]),int(row[3])
        except (OSError,IndexError,ValueError):return None
    def outcomes():
        try:return [dict(field.split('=',1) for field in row.split()) for row in trace.read_text().splitlines()]
        except OSError:return []
    def content():
        try:return values.read_text().splitlines()
        except OSError:return []
    def script_events():
        try:return script_trace.read_text().splitlines()
        except OSError:return []
    def frames(world):
        return script_events().count(f'editor world={world[0]}:{world[1]}')
    def expect_playback_status(status):
        driver.wait(lambda: any(row[5] == 'Playback status' and row[6] == status
                                for row in driver.rows()))
    def expect_primary_action(action):
        driver.wait(lambda: any(row[5] == 'Playback primary' and row[6] == action
                                for row in driver.rows()))
    def position():
        try:
            row=inspector.read_text().split()
            return row if len(row)==11 and float(row[7])>0 and float(row[8])>0 else None
        except (OSError,ValueError):return None
    def inspect_position():
        driver.click(hierarchy_author_row(driver,'Cube'))
        navigation=next((row for row in driver.rows() if row[1]=='2' and row[5]=='Transform' and row[2]!='6'),None)
        if navigation:driver.click(navigation)
        try:driver.inspector_row('位置 · Local')
        except RuntimeError:
            driver.click(driver.inspector_row('Transform',6));driver.inspector_row('位置 · Local')
        return float(driver.wait(position)[10])
    def change_position(value):
        row=driver.wait(position);point=float(row[7]),float(row[8]);driver.pointer_target(2)
        driver.send(5,value=227,modifiers=1024);driver.send(1,point);driver.send(2,point);driver.send(3,point);driver.send(6,value=227)
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4);driver.send(7,text=str(value));driver.send(5,value=40);driver.send(6,value=40)
        driver.wait(lambda:(row:=position()) and abs(float(row[10])-value)<.0001)
    try:
        driver.target('Cube',1)
        author=driver.wait(selected);baseline=driver.wait(lambda:content() and content()[0])
        expect_playback_status('已停止')
        expect_primary_action('播放')
        author_position=inspect_position()
        if script_isolation:
            driver.wait(lambda: frames(author)>0)
            assert all(row==f'editor world={author[0]}:{author[1]}' for row in script_events())
        executed=[]
        for index in range(2):
            driver.simulation(0,0)
            result=driver.wait(lambda:len(outcomes())>=2*index+1 and outcomes()[2*index])
            assert result['action']=='0' and result['completed']=='1',result
            running=tuple(map(int,result['runtime'].split(':')))
            assert running!=author and running not in executed and result['author']==f'{author[0]}:{author[1]}',result
            executed.append(running);driver.wait(lambda:selected()==running)
            expect_playback_status('正在播放')
            expect_primary_action('暂停')
            if script_isolation:
                runtime_events=driver.wait(lambda: rows if len(rows:=[
                    row for row in script_events() if row.startswith(f'runtime world={running[0]}:{running[1]} ')
                ])==2 else None)
                members={part.split('=')[1] for row in runtime_events for part in row.split() if part.startswith(('member=','target='))}
                assert len(members)==4, runtime_events
                editing_before_pause=frames(author)
            driver.wait(lambda:any(row.startswith(f'world={running[0]}:{running[1]} ') for row in content()))
            driver.simulation(1,1)
            expect_playback_status('已暂停')
            expect_primary_action('继续播放')
            current_position=inspect_position();change_position(current_position+3.25)
            assert not any(row[5] in ('应用到所有实例','豁免组件，仅修改当前实例') for row in driver.rows()),'Runtime property debugging entered author association handling'
            assert all(path.read_bytes()==before for path,before in originals.items()),'Paused debugging wrote an author asset'
            driver.simulation(3,1)
            if script_isolation:
                assert frames(author)==editing_before_pause,'Editor script still executed while the Play World owned the session'
            driver.simulation(0,0)
            expect_playback_status('正在播放')
            driver.simulation(2,2)
            stopped=driver.wait(lambda:len(outcomes())>=2*index+2 and outcomes()[2*index+1])
            assert stopped['action']=='1' and stopped['completed']=='1' and stopped['runtime']==result['runtime'],stopped
            driver.wait(lambda:selected()==author)
            expect_playback_status('已停止')
            if script_isolation:driver.wait(lambda:frames(author)>editing_before_pause)
            assert abs(inspect_position()-author_position)<.0001,'Stop kept the temporary runtime transform in the author World'
            assert [row for row in content() if row.startswith(f'world={author[0]}:{author[1]} ')]==[baseline], 'Play/Stop changed the original author content membership'
            assert all(path.read_bytes()==before for path,before in originals.items()),'Play/Stop wrote an author asset or its identity'
        quit_host(driver)
        assert driver.process.returncode==0,'Play/Stop left a native World or code owner blocking exit'
        if script_isolation:
            for row in script_events():
                mode,identity,*_=row.split()
                world=tuple(map(int,identity.split('=')[1].split(':')))
                assert (mode=='editor' and world==author) or (mode=='runtime' and world in executed),row
    finally:
        driver.close()
    cancelled=evidence/'cancelled.log';cancel_values=evidence/'cancelled-content.log'
    run=subprocess.run([str(host),'--runtime-config',str(project/'.tye/runtime.json'),'--epochs','80'],
        capture_output=True,text=True,timeout=60,env=dict(os.environ,TYE_SILENT_STARTUP='1',**{trace_variable:str(cancel_values)},
            TYE_TEST_STAGE2_EDITOR_PLAY_EPOCH='30',TYE_TEST_STAGE2_EDITOR_STOP_EPOCH='31',
            TYE_TEST_PLAYBACK_WORLD_TRACE=str(cancelled),
            TYE_EDITOR_LAYOUT_PATH=str(evidence/'cancel-layout.ini')))
    (evidence/'cancelled-host.log').write_text(run.stdout+run.stderr)
    assert run.returncode==0,run.stdout+run.stderr
    receipts=[dict(field.split('=',1) for field in row.split()) for row in cancelled.read_text().splitlines()]
    assert len(receipts)==1 and receipts[0]['action']=='0' and receipts[0]['completed']=='0',receipts
    assert len(cancel_values.read_text().splitlines())==1,'Cancelled preparation left a running content instance'
    assert all(path.read_bytes()==before for path,before in originals.items()),'Cancelled Play changed an author asset'
    for label,epochs in (('preparing-exit',31),('playing-exit',100)):
        shutdown_trace=evidence/(label+'.log')
        exited=subprocess.run([str(host),'--runtime-config',str(project/'.tye/runtime.json'),'--epochs',str(epochs)],
            capture_output=True,text=True,timeout=60,env=dict(os.environ,TYE_SILENT_STARTUP='1',
                TYE_TEST_STAGE2_EDITOR_PLAY_EPOCH='30',TYE_TEST_PLAYBACK_WORLD_TRACE=str(shutdown_trace),
                TYE_EDITOR_LAYOUT_PATH=str(evidence/(label+'-layout.ini'))))
        (evidence/(label+'-host.log')).write_text(exited.stdout+exited.stderr)
        assert exited.returncode==0,exited.stdout+exited.stderr
        assert 'runtime.host_root_retained' not in exited.stdout+exited.stderr,exited.stdout+exited.stderr
        if label=='playing-exit':assert 'action=0' in shutdown_trace.read_text() and 'completed=1' in shutdown_trace.read_text()
        assert all(path.read_bytes()==before for path,before in originals.items()),'Exiting playback changed an author asset'
    print('Content playback: two independent Worlds, pause/step/resume, exact author restoration, author files unchanged and clean retirement=ok')


def check_project_playback(project,host,evidence,prepare,world_key='main',script_isolation=False):
    manifest=json.loads((project/'.tye/project.json').read_text())
    profile=project/manifest['defaultLaunchProfile'];original=profile.read_bytes()
    try:
        settings=json.loads(original);next(row for row in settings['worlds'] if row['key']==world_key)['startActive']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n');prepare()
        check_playback_isolation(project,host,evidence,script_isolation)
    finally:
        profile.write_bytes(original);prepare()


def check_world_scene_export(project,host,evidence,prepare):
    evidence.mkdir(parents=True,exist_ok=True)
    profile=project/'.tye/Profiles/Editor.json'
    original=profile.read_bytes()
    config=json.loads(original)
    world=next(row for row in config['worlds'] if row['key']=='main')
    world['startActive']=True
    definition=project/world['content']
    before=definition.read_bytes()
    authored=json.loads(before)
    exported=project/'Source/Assets/Scenes/World.scene'
    metadata=Path(str(exported)+'.tyemeta')
    assert not exported.exists() and not metadata.exists()
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1',
            'TYE_TEST_CONTENT_INSTANCE_TRACE':str(evidence/'content.log')})
    try:
        profile.write_text(json.dumps(config,ensure_ascii=False,indent=2)+'\n')
        prepare()
        driver=NativeDriver(args,evidence,'world-scene')
        try:
            driver.target('Cube',1)
            driver.click(hierarchy_author_row(driver,'内容实例'))
            driver.click(hierarchy_author_row(driver,'将 World 另存为 Scene'))
            driver.wait(lambda:exported.exists() and metadata.exists())
            scene=json.loads(exported.read_text())
            assert scene['kind']=='scene' and not scene.get('primary')
            assert sorted(scene['entities'],key=lambda entity:entity['id'])==sorted(authored['entities'],key=lambda entity:entity['id'])
            refs=scene.get('scenes',[])+scene.get('prefabs',[])
            assert sorted(refs,key=lambda ref:ref['id'])==sorted(authored['instances'],key=lambda ref:ref['id'])
            assert definition.read_bytes()==before
            quit_host(driver)
            assert driver.process.returncode==0
        finally:
            driver.close()
    finally:
        profile.write_bytes(original)
    # Reopen the exact exported content as the complete author route. The
    # playback check then executes the two original nested script instances.
    asset=json.loads(metadata.read_text())['assetId']
    authored['entities']=[]
    authored['instances']=[dict(id=uuid.uuid4().hex,asset=dict(asset=asset,subresource=''),overrides=[])]
    definition.write_text(json.dumps(authored,ensure_ascii=False,indent=2)+'\n')
    prepare()


def check_authored_content_preview(project,host,evidence,prepare,capture_graph=False,world_key='main'):
    """Capture the original Render World/Game view via the real close flow."""
    evidence.mkdir(parents=True,exist_ok=True)
    manifest=json.loads((project/'.tye/project.json').read_text());profile=project/manifest['defaultLaunchProfile'];original=profile.read_bytes()
    preview=project/'.tye/last-preview.png';previous=preview.read_bytes() if preview.exists() else None
    driver=None
    try:
        settings=json.loads(original);next(row for row in settings['worlds'] if row['key']==world_key)['startActive']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n');prepare()
        for title,window in [('World',3),('Game',4)]:
            layout=project/'.tye/User'/('content-acceptance-'+title.lower()+'.ini');layout.parent.mkdir(parents=True,exist_ok=True)
            if layout.exists():layout.rename(evidence/(title.lower()+'-previous-layout.ini'))
            args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
                runtime_config=project/'.tye/runtime.json',use_project_archive=True,
                environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'3','TYE_EDITOR_LAYOUT_PATH':str(layout),
                    'TYE_TEST_STAGE2_WORLD_CAMERA_TRACE':str(evidence/(title.lower()+'-camera.log')),
                    'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/(title.lower()+'-console.log')),
                    'TYE_TEST_CONTENT_INSTANCE_TRACE':str(evidence/(title.lower()+'-content.log')),
                    'TYE_TEST_PROJECT_CONTENT_TRACE':str(evidence/(title.lower()+'-project-content.log')),
                    'TYE_TEST_DEFAULT_WORLD_CONTENT_TRACE':str(evidence/(title.lower()+'-default-content.log')),
                    'TYE_TEST_STAGE2_RENDER_SNAPSHOT_TRACE':str(evidence/(title.lower()+'-render.log')),'TYE_TEST_WORLD_OPEN_TRACE':str(evidence/(title.lower()+'-open.log'))})
            if capture_graph:
                graph=evidence/(title.lower()+'-graph.json');assert not graph.exists(),'Graph capture requires a fresh exact evidence path';args.environment['TYE_TEST_HOST_DAG_EXPORT']=str(graph);args.environment['TYE_TEST_HOST_DAG_METADATA_ONLY']='1'
            driver=NativeDriver(args,evidence,'pixels-'+title.lower());driver.deadline=time.monotonic()+60
            content=next(row for row in settings['worlds'] if row['key']==world_key)['content']
            # Opening an active World replaces the initial dock host.
            driver.target('Panel tab', 1)
            for _ in range(3):
                driver.click(settled_source_author_row(driver, 'Content drawer'))
                if driver.observe(lambda: any(row[5] == 'Content drawer body' for row in driver.rows())):
                    break
            else:
                raise RuntimeError('The active World did not open the content drawer')
            parts=Path(content).parent.parts
            for count in range(1,len(parts)+1):driver.directory('/'.join(parts[:count]))
            for attempt in range(3):
                settled_source_author_row(driver,'ProjectFile:'+content)
                time.sleep(.35)
                driver.double_click(driver.target('ProjectFile:'+content,0))
                if driver.observe(lambda:any(row[5]=='World document:'+content for row in driver.rows())):break
            else:raise RuntimeError('The settled World file did not open its original document tab')
            if any(row[5] == 'Content drawer body' for row in driver.rows()):
                driver.click(driver.target('Content drawer', 0))
                driver.wait(lambda: not any(row[5] == 'Content drawer body' for row in driver.rows()))
            def visible(panel):
                return any(row[1] == str(panel) and row[5] == 'Panel tab' for row in driver.rows())
            if title == 'Game' and not visible(window):
                driver.click(driver.target('Window',0));group=driver.target(title,0,0);driver.pointer_target(0);driver.send(1,driver.point(group))
                driver.click(driver.target(title,0,window))
            driver.wait(lambda: visible(window))
            if title == 'World' and visible(4):
                # The preview prefers Game even when both panels are docked.
                driver.click(driver.target('Panel actions', 4))
                driver.click(driver.target('Close panel', 0))
                driver.wait(lambda: visible(3) and not visible(4))
            frame=max(int(row[0]) for row in driver.rows());driver.wait(lambda:max((int(row[0]) for row in driver.rows()),default=0)>=frame+12)
            before=preview.read_bytes() if preview.exists() else None
            snapshot=evidence/(title.lower()+'-render.log')
            driver.wait(lambda:snapshot.exists() and int(snapshot.read_text().splitlines()[-1].split()[1])>=2)
            quit_host(driver);driver.log.close();driver=None
            assert preview.exists() and preview.read_bytes()!=before,'Original Render close capture was not saved for '+title
            shutil.copy2(preview,evidence/(title.lower()+'.png'))
            if layout.exists():layout.rename(evidence/(title.lower()+'-layout.ini'))
        print(project.name+': authored World/Game original GPU capture, paused editor and native close=ok')
    finally:
        if driver is not None:driver.close()
        profile.write_bytes(original);prepare()
        if previous is None:
            if preview.exists():preview.rename(evidence/'last-generated-preview.png')
        else:preview.write_bytes(previous)


def check_material_author(project,host,evidence,prepare=None):
    """Edit the real material file with no World, then observe live adoption."""
    evidence.mkdir(parents=True,exist_ok=True)
    material=project/'Source/Assets/Materials/DefaultCube.material';original=material.read_bytes()
    copied=project/'Source/Assets/Materials/MaterialCopy.material';copied_metadata=Path(str(copied)+'.tyemeta')
    assert not copied.exists() and not copied_metadata.exists(),'Material Save As fixture requires its own new asset pair'
    trace=evidence/'material-values.log';preview=project/'.tye/last-preview.png'
    previous_preview=preview.read_bytes() if preview.exists() else None
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_DEFAULT_MATERIAL_TRACE':str(trace),
            'TYE_TEST_STAGE2_RENDER_SNAPSHOT_TRACE':str(evidence/'render.log')})
    driver=None
    def roughness():
        data=material.read_bytes();assert struct.unpack_from('<I',data,4)[0]==2,'Expected the stable identity material format'
        length=struct.unpack_from('<I',data,24)[0]
        return struct.unpack_from('<f',data,28+length+8+8*4)[0]
    def open_material(driver):
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Materials'):driver.click(driver.target('Directory:'+path,0))
        driver.click(driver.target('ProjectFile:Source/Assets/Materials/DefaultCube.material',0))
        driver.wait(lambda:any(row[5]=='保存材质' for row in driver.rows()));source_author_row(driver,'保存材质')
        driver.click(driver.target('Content drawer',0))
    def edit(driver,value,label='Roughness'):
        row=source_author_row(driver,label);driver.click(row)
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4);driver.send(7,text=value);driver.send(5,value=40);driver.send(6,value=40)
        def adopted():
            row=next((row for row in driver.rows() if row[5]==label),None)
            if not row:return False
            try:
                actual=list(map(float,row[6].split(',')));expected=list(map(float,value.split(',')))
                return len(actual)==len(expected) and all(abs(a-b)<.00001 for a,b in zip(actual,expected))
            except ValueError:return row[6]==value
        driver.wait(adopted)
    try:
        driver=NativeDriver(args,evidence,'material');driver.deadline=time.monotonic()+90;open_material(driver)
        before=roughness();edit(driver,'0.25');assert material.read_bytes()==original,'Editing a material wrote the draft before Save'
        driver.send(9);driver.click(driver.target('返回编辑',0))
        assert material.read_bytes()==original and driver.process.poll() is None,'Cancelling the unsaved material exit lost the draft or wrote its source'
        driver.click(source_author_row(driver,'撤销材质修改'));driver.wait(lambda:abs(float(source_author_row(driver,'Roughness')[6])-before)<.0001)
        driver.click(source_author_row(driver,'重做材质修改'));driver.wait(lambda:source_author_row(driver,'Roughness')[6]=='0.25')
        driver.click(source_author_row(driver,'保存材质'));driver.wait(lambda:abs(roughness()-.25)<.0001)
        quit_host(driver);driver.log.close();driver=None
        driver=NativeDriver(args,evidence,'material-reopen');driver.deadline=time.monotonic()+70;open_material(driver)
        assert source_author_row(driver,'Roughness')[6]=='0.25','Reopened material did not retain its saved value'
        driver.click(driver.target('Content drawer',0))
        driver.click(driver.target('Directory:Source/Assets',0))
        driver.click(driver.target('Directory:Source/Assets/Worlds',0))
        for attempt in range(3):
            settled_source_author_row(driver,'ProjectFile:Source/Assets/Worlds/Default.world');time.sleep(.35)
            for _ in range(2):driver.click(driver.target('ProjectFile:Source/Assets/Worlds/Default.world',0))
            if driver.observe(lambda:any(row[5]=='Cube' and row[1]=='1' for row in driver.rows())):break
        driver.target('World document:Source/Assets/Worlds/Default.world',0)
        driver.wait(lambda:trace.exists() and 'roughness=0.25 ' in trace.read_text())
        open_material(driver);edit(driver,'0.75');driver.click(source_author_row(driver,'保存材质'))
        driver.wait(lambda:abs(roughness()-.75)<.0001 and 'roughness=0.75 ' in trace.read_text())
        edit(driver,'0.8,0.05,0.05,1','BaseColor');driver.click(source_author_row(driver,'保存材质'))
        driver.wait(lambda:trace.exists() and 'color=0.800000012,0.0500000007,0.0500000007' in trace.read_text())
        saved_material=material.read_bytes()
        edit_source_author(driver,'新材质路径','Source/Assets/Materials/MaterialCopy.material');driver.click(source_author_row(driver,'另存新材质'))
        driver.wait(lambda:copied.exists() and copied_metadata.exists())
        assert copied.read_bytes()==saved_material and material.read_bytes()==saved_material and len(json.loads(copied_metadata.read_text())['assetId'])==32,'Material Save As changed its original values or failed to publish a new persistent identity'
        source_author_row(driver,'Source/Assets/Materials/MaterialCopy.material')
        driver.click(source_author_row(driver,'另存新材质'))
        source_author_row(driver,'The new render asset or its metadata already exists; both original files are retained.')
        assert copied.read_bytes()==saved_material and material.read_bytes()==saved_material,'Occupied material Save As replaced a source asset'
        driver.click(driver.target('World document:Source/Assets/Worlds/Default.world',0))
        driver.wait(lambda:any(row[1]=='3' and row[5]=='Panel tab' for row in driver.rows()))
        rendered=evidence/'render.log';driver.wait(lambda:rendered.exists() and int(rendered.read_text().splitlines()[-1].split()[1])>=2)
        quit_host(driver);driver.log.close();driver=None
        if prepare:check_authored_content_preview(project,host,evidence/'colored-preview',prepare)
        elif preview.exists() and preview.read_bytes()!=previous_preview:shutil.copy2(preview,evidence/'material-world.png')
        print('Material author: Static Inspector, retained draft, undo/redo, save, fresh-process reopen and live original Render adoption=ok')
    finally:
        if driver is not None:driver.close()
        material.write_bytes(original)
        copied.unlink(missing_ok=True);copied_metadata.unlink(missing_ok=True)
        if previous_preview is not None:preview.write_bytes(previous_preview)
        if prepare:prepare()


def check_asset_relocation(project,host,evidence,prepare):
    """Move real referenced author assets through the original Static queue."""
    evidence.mkdir(parents=True,exist_ok=True)
    pairs=[('Materials/DefaultCube.material','Materials/MovedCube.material'),('Shaders/Standard.shader','Shaders/MovedStandard.shader'),('Scenes/Default.scene','Scenes/MovedScene.scene')]
    original={};destinations=[];driver=None
    for before,after in pairs:
        source=project/'Source/Assets'/before;target=project/'Source/Assets'/after
        for suffix in ('','.tyemeta'):
            original[Path(str(source)+suffix)]=Path(str(source)+suffix).read_bytes();destination=Path(str(target)+suffix)
            assert not destination.exists(),'Asset relocation fixture requires its own unused destination pair';destinations.append(destination)
    occupied=project/'Source/Assets/Materials/Occupied.material';occupied_meta=Path(str(occupied)+'.tyemeta')
    assert not occupied.exists() and not occupied_meta.exists()
    occupied.write_bytes(original[project/'Source/Assets/Materials/DefaultCube.material']);occupied_meta.write_text(json.dumps({'schemaVersion':1,'assetId':uuid.uuid4().hex})+'\n')
    world=project/'Source/Assets/Worlds/Default.world';world_before=world.read_bytes()
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_CONTENT_PUBLICATION_TRACE':str(evidence/'publication.log')})
    def open_file(relative):
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        parts=Path(relative).parent.parts
        for count in range(1,len(parts)+1):driver.directory('/'.join(parts[:count]))
        driver.click(driver.target('ProjectFile:'+relative,0));driver.click(driver.target('Content drawer',0))
    try:
        prepare();driver=NativeDriver(args,evidence,'relocate');driver.deadline=time.monotonic()+150
        open_file('Source/Assets/Materials/DefaultCube.material')
        edit_source_author(driver,'目标资产路径',occupied.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'移动资产，保留身份'))
        source_author_row(driver,'原资产需要完整身份元数据，目标文件和元数据必须都不存在')
        assert all(path.read_bytes()==data for path,data in original.items()),'Occupied relocation destination changed original assets'
        for before,after in pairs:
            old=project/'Source/Assets'/before;new=project/'Source/Assets'/after
            open_file(old.relative_to(project).as_posix());edit_source_author(driver,'目标资产路径',new.relative_to(project).as_posix())
            driver.click(settled_source_author_row(driver,'移动资产，保留身份'))
            driver.wait(lambda:not old.exists() and not Path(str(old)+'.tyemeta').exists() and new.exists() and Path(str(new)+'.tyemeta').exists())
            source_author_row(driver,'资产已移动，身份和引用已保留')
            assert new.read_bytes()==original[old] and Path(str(new)+'.tyemeta').read_bytes()==original[Path(str(old)+'.tyemeta')],'Relocation changed domain bytes or persistent identity'
        assert world.read_bytes()==world_before,'Identity relocation rewrote a referencing World route'
        driver.click(driver.target('Content drawer',0));driver.directory('Source/Assets');driver.directory('Source/Assets/Worlds')
        for _ in range(2):driver.click(driver.target('ProjectFile:Source/Assets/Worlds/Default.world',0))
        driver.target('World document:Source/Assets/Worlds/Default.world',0);driver.target('Cube',1)
        open_file('Source/Assets/Materials/MovedCube.material');edit_source_author(driver,'目标资产路径','Source/Assets/Materials/Blocked.material')
        driver.click(settled_source_author_row(driver,'移动资产，保留身份'));source_author_row(driver,'请在打开 World 前移动或改名资产；原文件保持不变。')
        assert not (project/'Source/Assets/Materials/Blocked.material').exists() and (project/'Source/Assets/Materials/MovedCube.material').read_bytes()==original[project/'Source/Assets/Materials/DefaultCube.material'],'Loaded-world relocation did not preserve original content'
        quit_host(driver);driver.log.close();driver=None
        check_authored_content_preview(project,host,evidence/'pixels',prepare)
        print('Asset relocation: Static Material/Shader/Scene UI, unchanged identities/references, occupied target and loaded-World refusals, fresh-process World/Game recovery=ok')
    finally:
        if driver is not None:driver.close()
        for path,data in original.items():path.write_bytes(data)
        for path in destinations:path.unlink(missing_ok=True)
        occupied.unlink(missing_ok=True);occupied_meta.unlink(missing_ok=True);prepare()


def check_primitive_material_assignment(project,host,evidence,prepare):
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/'Source/Assets/Scenes/Default.scene';original=source.read_bytes();material=project/'Source/Assets/Materials/Assigned.material';metadata=Path(str(material)+'.tyemeta')
    assert not material.exists() and not metadata.exists(),'Material assignment fixture requires its own exact source/metadata pair'
    shader=project/'Source/Assets/Shaders/Assigned.shader';shader_metadata=Path(str(shader)+'.tyemeta');shader_id=uuid.uuid4().hex
    assert not shader.exists() and not shader_metadata.exists(),'Material assignment requires its own distinct Shader identity'
    assigned=uuid.uuid4().hex;default='dff31a89219c4d05914c0876a1ecd082';data=bytearray((project/'Source/Assets/Materials/DefaultCube.material').read_bytes())
    size=struct.unpack_from('<I',data,24)[0];struct.pack_into('<4f',data,28+size+8,.8,.04,.04,1)
    struct.pack_into('<QQ',data,8,int(shader_id[:16],16),int(shader_id[16:],16));shader.write_bytes((project/'Source/Assets/Shaders/Standard.shader').read_bytes())
    shader_metadata.write_text(json.dumps({'schemaVersion':1,'assetId':shader_id})+'\n')
    material.write_bytes(data);metadata.write_text(json.dumps({'schemaVersion':1,'assetId':assigned})+'\n');trace=evidence/'material.log';publication=evidence/'publication.log';driver=None
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_DEFAULT_MATERIAL_TRACE':str(trace),'TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publication)})
    def assigned_to(name):
        entity=next(row for row in json.loads(source.read_text())['entities'] if row['name']==name)
        record=next(row for row in entity['records'] if row['type']=='c061ddca3ff36f50')
        return next(row['value']['asset'] for row in record['fields'] if row['id']=='0000000000000002')
    def open_scene():
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Scenes'):driver.directory(path)
        driver.click(driver.target('ProjectFile:Source/Assets/Scenes/Default.scene',0));driver.target('保存源资产');driver.click(driver.target('Content drawer',0))
    def choose(name,path,cancel=False):
        driver.click(settled_source_author_row(driver,'选择实体 '+name))
        row=settled_source_author_row(driver,'Material：Materials/'+('DefaultCube.material' if assigned_to(name)==default else 'Assigned.material'))
        driver.click(row);source_author_row(driver,'取消资源选择')
        if cancel:driver.click(settled_source_author_row(driver,'取消资源选择'));return
        driver.click(settled_source_author_row(driver,'使用 Source/Assets/Materials/'+path))
        source_author_row(driver,'Material：Materials/'+path)
    try:
        prepare();driver=NativeDriver(args,evidence,'assign');driver.deadline=time.monotonic()+160;open_scene()
        choose('Cube','Assigned.material',True);assert source.read_bytes()==original,'Cancelling the asset picker modified source content'
        choose('Cube','Assigned.material');assert source.read_bytes()==original,'Material assignment wrote the source before Save'
        driver.click(settled_source_author_row(driver,'保存源资产'));driver.wait(lambda:assigned_to('Cube')==assigned and assigned_to('Cube (1)')==default)
        driver.click(driver.target('Content drawer',0));driver.directory('Source/Assets');driver.directory('Source/Assets/Worlds')
        for _ in range(2):driver.click(driver.target('ProjectFile:Source/Assets/Worlds/Default.world',0))
        driver.target('World document:Source/Assets/Worlds/Default.world',0)
        driver.wait(lambda:trace.exists() and 'asset='+assigned in trace.read_text() and 'asset='+default in trace.read_text())
        before={name:hierarchy_author_row(driver,name)[2] for name in ('Cube','Cube (1)','Skybox','Directional Light')}
        open_scene();choose('Cube (1)','Assigned.material');driver.click(settled_source_author_row(driver,'保存源资产'));driver.wait(lambda:assigned_to('Cube (1)')==assigned)
        driver.wait(lambda:publication.read_text().count('phase=4 saved=1')>=2)
        choose('Cube','DefaultCube.material');driver.click(settled_source_author_row(driver,'保存源资产'));driver.wait(lambda:assigned_to('Cube')==default)
        driver.wait(lambda:publication.read_text().count('phase=4 saved=1')>=3)
        driver.click(driver.target('World document:Source/Assets/Worlds/Default.world',0))
        assert all(hierarchy_author_row(driver,name)[2]==identity for name,identity in before.items()),'Material reassignment replaced original content or World-owned entity identities'
        assert assigned_to('Cube')==default and assigned_to('Cube (1)')==assigned,'One renderer material assignment changed another authored renderer'
        quit_host(driver);driver.log.close();driver=None
        check_authored_content_preview(project,host,evidence/'pixels',prepare)
        print('Primitive material assignment: identity picker/cancel, draft/save, distinct Shader/material resource bindings, loaded-world reassignment, independent renderers and fresh-process World/Game recovery=ok')
    finally:
        if driver is not None:driver.close()
        source.write_bytes(original);material.unlink(missing_ok=True);metadata.unlink(missing_ok=True);shader.unlink(missing_ok=True);shader_metadata.unlink(missing_ok=True);prepare()


def check_material_texture_authoring(project,host,evidence,prepare,import_settings=False):
    """Author color/linear PNG references and adopt original-owner GPU images."""
    evidence.mkdir(parents=True,exist_ok=True)
    assets=project/'Source/Assets';source=assets/'Scenes/Default.scene';original=source.read_bytes();image=assets/'Textures/MaterialPattern.png';image_meta=Path(str(image)+'.tyemeta')
    material=assets/'Materials/Textured.material';material_meta=Path(str(material)+'.tyemeta');owned=[image,image_meta,material,material_meta]
    assert not any(path.exists() for path in owned),'Texture authoring requires its own exact source/metadata paths'
    def png(colors):
        def chunk(kind,data):return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data)&0xffffffff)
        rows=b''.join(b'\x00'+b''.join(bytes(colors[(x//2+y//2)%2]) for x in range(8)) for y in range(8))
        return b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',8,8,8,6,0,0,0))+chunk(b'IDAT',zlib.compress(rows))+chunk(b'IEND',b'')
    image.parent.mkdir(parents=True,exist_ok=True);identity=None;image.write_bytes(png([(240,35,25,255),(25,45,240,255)]));image_before=image.read_bytes()
    driver=None;trace=evidence/'materials.log';publication=evidence/'publication.log';backup=evidence/'image-metadata.backup'
    assert not backup.exists(),'Texture authoring requires its own metadata backup'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publication),'TYE_TEST_DEFAULT_MATERIAL_TRACE':str(trace),'TYE_TEST_DEFAULT_RECIPE_TRACE':str(evidence/'recipe-bind.log'),'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log'),'TYE_TEST_PLAYBACK_WORLD_TRACE':str(evidence/'playback.log')})
    def open_file(path):
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        parts=Path(path).parent.parts
        for count in range(1,len(parts)+1):driver.directory('/'.join(parts[:count]))
        driver.click(driver.target('ProjectFile:'+path,0));driver.click(driver.target('Content drawer',0))
    def references():
        # The portable interface encodes 19 scalar words; native POD padding
        # is deliberately absent from the author contract.
        data=material.read_bytes();key=struct.unpack_from('<I',data,24)[0];offset=28+key+8+19*4;result=[]
        for _ in range(6):
            high,low,count=struct.unpack_from('<QQI',data,offset);offset+=20;result.append((f'{high:016x}{low:016x}',data[offset:offset+count].decode()));offset+=count
        assert offset+8==len(data),'Unexpected material portable footer extent'
        return result
    def save_source(expected_error=None):
        # The watcher shares the configured preparation capacity with this
        # author operation. Retry its explicit backpressure through the same
        # Save control, after observing that the rejected ticket is terminal.
        while time.monotonic()<driver.deadline:
            previous=len(publication.read_text().splitlines()) if publication.exists() else 0
            driver.click(settled_source_author_row(driver,'保存源资产'))
            def terminal():
                rows=publication.read_text().splitlines()[previous:] if publication.exists() else []
                return next((row for row in reversed(rows) if ' phase=4 ' in row or ' phase=5 ' in row),None)
            result=driver.wait(terminal)
            if ' phase=5 ' in result:
                assert ' saved=0 ' in result and source.read_bytes()==original and hierarchy_author_row(driver,'Cube')[2]==entity,'Rejected resource preparation changed source or native content'
                if ' code=resource.prepare_busy ' in result:continue
                assert expected_error and ' code='+expected_error+' ' in result,result
            else:assert not expected_error and ' saved=1 ' in result,result
            return
        raise RuntimeError('Resource preparation did not leave backpressure before the author deadline')
    try:
        prepare();driver=NativeDriver(args,evidence,'textures');driver.deadline=time.monotonic()+150
        open_file(image.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'登记资产身份'));driver.wait(lambda:image_meta.exists())
        identity=json.loads(image_meta.read_text())['assetId'];metadata_before=image_meta.read_bytes();mtime=image_meta.stat().st_mtime_ns
        source_author_row(driver,'资产身份：'+identity);driver.click(settled_source_author_row(driver,'登记资产身份'));source_author_row(driver,'资产身份：'+identity)
        assert image.read_bytes()==image_before and image_meta.read_bytes()==metadata_before and image_meta.stat().st_mtime_ns==mtime,'Import identity registration changed original source bytes or an existing identity'
        driver.click(driver.target('Content drawer',0));driver.click(driver.target('Directory:',0));driver.click(driver.target('Content drawer',0))
        source_author_row(driver,'新建材质');edit_source_author(driver,'新材质路径',material.relative_to(project).as_posix())
        edit_source_author(driver,'BaseColor PNG 项目路径',image.relative_to(project).as_posix());edit_source_author(driver,'Roughness PNG 项目路径',image.relative_to(project).as_posix())
        driver.click(settled_source_author_row(driver,'新建材质'));driver.wait(lambda:material.exists() and material_meta.exists())
        values=references();assert values[0]==(identity,'Image') and values[3]==(identity,'LinearImage'),'Material did not persist its image identity and explicit color/data outputs'
        material_id=json.loads(material_meta.read_text())['assetId']
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Worlds'):driver.directory(path)
        driver.double_click(driver.target('ProjectFile:Source/Assets/Worlds/Default.world',0))
        driver.target('Cube',1);entity=hierarchy_author_row(driver,'Cube')[2]
        open_file('Source/Assets/Scenes/Default.scene');driver.click(settled_source_author_row(driver,'选择实体 Cube'));driver.click(settled_source_author_row(driver,'Material：Materials/DefaultCube.material'))
        driver.click(settled_source_author_row(driver,'使用 Source/Assets/Materials/Textured.material'))
        image_meta.rename(backup)
        save_source('project.asset_missing')
        assert source.read_bytes()==original and hierarchy_author_row(driver,'Cube')[2]==entity,'Missing image preparation published partial source or native content'
        backup.rename(image_meta);save_source()
        assert hierarchy_author_row(driver,'Cube')[2]==entity,'Texture material adoption replaced the original renderer entity'
        driver.click(driver.target('Output Log drawer',0))
        before=sum('asset='+material_id in row for row in trace.read_text().splitlines());image.write_bytes(png([(35,235,45,255),(235,225,25,255)]))
        driver.wait(lambda:sum('asset='+material_id in row for row in trace.read_text().splitlines())>before)
        assert any('asset='+material_id in row and ' image0=' in row and 'image0=0 ' not in row and not row.endswith('image3=0') for row in trace.read_text().splitlines()),'Image refresh did not publish both original-owner color and data image versions'
        if import_settings:
            def image_versions():
                for row in reversed(trace.read_text().splitlines()):
                    if 'asset='+material_id in row:
                        fields=dict(field.split('=',1) for field in row.split());return fields['image0'],fields['image3']
            pixels=image.read_bytes();authored=source.read_bytes();before=image_versions();open_file(image.relative_to(project).as_posix())
            driver.click(settled_source_author_row(driver,'重新载入导入设置'))
            metadata=image_meta.read_bytes();driver.click(settled_source_author_row(driver,'垂直翻转'))
            driver.click(settled_source_author_row(driver,'撤销导入修改'));driver.click(settled_source_author_row(driver,'重做导入修改'))
            assert image_meta.read_bytes()==metadata,'Import draft/undo wrote before explicit Save'
            driver.click(settled_source_author_row(driver,'保存导入设置'));driver.wait(lambda:json.loads(image_meta.read_text()).get('importSettings',{}).get('values',{}).get('flipY') is True)
            driver.wait(lambda:image_versions()!=before)
            assert image.read_bytes()==pixels and source.read_bytes()==authored and json.loads(image_meta.read_text())['assetId']==identity and hierarchy_author_row(driver,'Cube')[2]==entity,'Import adoption rewrote source pixels/identity or replaced original content'
            before=image_versions();console=evidence/'console.log';imports=console.read_text().count('resource.importer_unloaded ResourceManager unloaded importer tye.image.')
            broken=json.loads(image_meta.read_text());broken['importSettings']['values']['flipY']=1;image_meta.write_text(json.dumps(broken)+'\n')
            driver.click(settled_source_author_row(driver,'重新载入导入设置'));source_author_row(driver,'An import option requires an explicit boolean.')
            driver.wait(lambda:console.read_text().count('resource.importer_unloaded ResourceManager unloaded importer tye.image.')>imports)
            assert image_versions()==before and hierarchy_author_row(driver,'Cube')[2]==entity,'Rejected import settings changed the accepted GPU image or actor'
            driver.click(settled_source_author_row(driver,'恢复默认导入设置'));driver.click(settled_source_author_row(driver,'保存导入设置'))
            driver.wait(lambda:json.loads(image_meta.read_text())['importSettings']['values']['flipY'] is False);driver.wait(lambda:image_versions()!=before)
            driver.simulation(0,0);playback=evidence/'playback.log';driver.wait(lambda:playback.exists() and 'action=0' in playback.read_text() and 'completed=1' in playback.read_text())
            open_file(image.relative_to(project).as_posix());metadata=image_meta.read_bytes();driver.click(settled_source_author_row(driver,'垂直翻转'));driver.click(settled_source_author_row(driver,'保存导入设置'))
            source_author_row(driver,'停止播放后再保存导入设置；草稿保留');assert image_meta.read_bytes()==metadata,'Playing import author changed metadata'
            driver.click(settled_source_author_row(driver,'放弃导入草稿并重新载入'));driver.simulation(2,2);driver.wait(lambda:'action=1' in playback.read_text() and 'completed=1' in playback.read_text().splitlines()[-1])
            assert image.read_bytes()==pixels and source.read_bytes()==authored and hierarchy_author_row(driver,'Cube')[2]==entity,'Import playback/Stop changed original author content'
        quit_host(driver);driver.log.close();driver=None
        check_authored_content_preview(project,host,evidence/'pixels',prepare)
        print('Material textures: actual PNG identity registration/idempotence, color/linear outputs, Static creation, missing-image refusal/retry, original renderer adoption, hot refresh and new-process World/Game recovery=ok')
    finally:
        if driver is not None:driver.close()
        source.write_bytes(original)
        if backup.exists():backup.rename(image_meta)
        for path in owned:path.unlink(missing_ok=True)
        prepare()


def check_existing_material_dependencies(project,host,evidence,prepare):
    """Replace one resident material recipe through its real two-World owners."""
    evidence.mkdir(parents=True,exist_ok=True)
    assets=project/'Source/Assets';material=assets/'Materials/DefaultCube.material';profile=project/'.tye/Profiles/Editor.json'
    source=assets/'Scenes/Default.scene';world=assets/'Worlds/Default.world';second=assets/'Worlds/MaterialDependencies.world'
    originals={path:path.read_bytes() for path in (material,profile,source,world)}
    identity_before=Path(str(material)+'.tyemeta').read_bytes()
    shader=assets/'Shaders/Dependency.shader';image_a=assets/'Textures/DependencyA.png';image_b=assets/'Textures/DependencyB.png'
    owned=[shader,Path(str(shader)+'.tyemeta'),image_a,Path(str(image_a)+'.tyemeta'),image_b,Path(str(image_b)+'.tyemeta'),second,Path(str(second)+'.tyemeta')]
    assert not any(path.exists() for path in owned),'Material dependency fixture requires new exact source/metadata pairs'
    def png(colors):
        def chunk(kind,data):return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data)&0xffffffff)
        rows=b''.join(b'\0'+b''.join(bytes(colors[(x//2+y//2)%2]) for x in range(8)) for y in range(8))
        return b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',8,8,8,6,0,0,0))+chunk(b'IDAT',zlib.compress(rows))+chunk(b'IEND',b'')
    image_a.parent.mkdir(parents=True,exist_ok=True);image_a.write_bytes(b'invalid original PNG');image_b.write_bytes(png([(225,35,25,255),(25,35,225,255)]))
    shader_bytes=bytearray((assets/'Shaders/Standard.shader').read_bytes());struct.pack_into('<I',shader_bytes,8,0);shader.write_bytes(shader_bytes)
    shader_id=uuid.uuid4().hex;Path(str(shader)+'.tyemeta').write_text(json.dumps({'schemaVersion':1,'assetId':shader_id})+'\n')
    other=json.loads(originals[world]);other['name']='Material dependencies second World';second.write_text(json.dumps(other,ensure_ascii=False,indent=2)+'\n')
    Path(str(second)+'.tyemeta').write_text(json.dumps({'schemaVersion':1,'assetId':uuid.uuid4().hex})+'\n')
    settings=json.loads(originals[profile]);settings['worlds'][0]['startActive']=True
    settings['worlds'].append({'key':'materialDependencies','content':second.relative_to(project).as_posix(),'startActive':True})
    for package in settings['enabledPlugins']:
        if 'main' in package['worlds']:package['worlds'].append('materialDependencies')
    profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n')
    trace=evidence/'materials.log';publication=evidence/'publication.log';driver=None;fault=evidence/'fault.txt';playback=evidence/'playback.log'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2','TYE_TEST_STAGE2_EDITOR_ACTION_ALL_WORLDS':'1',
            'TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publication),'TYE_TEST_DEFAULT_MATERIAL_TRACE':str(trace),'TYE_TEST_DEFAULT_RECIPE_TRACE':str(evidence/'recipe.log'),'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log'),
            'TYE_TEST_CONTENT_PUBLICATION_FAULT_PATH':str(fault),'TYE_TEST_PLAYBACK_WORLD_TRACE':str(playback)})
    def open_file(path):
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        parts=Path(path).parent.parts
        for depth in range(1,len(parts)+1):driver.click(driver.target('Directory:'+'/'.join(parts[:depth]),0))
        driver.click(driver.target('ProjectFile:'+path,0));driver.click(driver.target('Content drawer',0))
    def values():
        data=material.read_bytes();length=struct.unpack_from('<I',data,24)[0];at=28+length+8+19*4;references=[]
        for _ in range(6):
            high,low,count=struct.unpack_from('<QQI',data,at);at+=20;references.append((f'{high:016x}{low:016x}',data[at:at+count].decode()));at+=count
        return f'{struct.unpack_from("<Q",data,8)[0]:016x}{struct.unpack_from("<Q",data,16)[0]:016x}',references
    def material_rows():
        result={}
        if trace.exists():
            for row in trace.read_text().splitlines():
                fields=dict(field.split('=',1) for field in row.split());result[fields['world']]=fields
        return result
    def save(refuse=False,cancel=False):
        before=material.read_bytes()
        while time.monotonic()<driver.deadline:
            previous=len(publication.read_text().splitlines()) if publication.exists() else 0
            driver.click(settled_source_author_row(driver,'保存材质'))
            def terminal():
                rows=publication.read_text().splitlines()[previous:] if publication.exists() else []
                return next((row for row in reversed(rows) if any(' phase='+str(phase)+' ' in row for phase in (4,5,6))),None)
            result=driver.wait(terminal)
            if ' phase=5 ' in result:
                assert ' saved=0 ' in result and material.read_bytes()==before and all(hierarchy_author_row(driver,name)[2]==entity for name,entity in entities.items()),'Refused dependency publication changed source or original native members'
                if ' code=resource.prepare_busy ' in result:continue
                assert refuse,result
            elif ' phase=6 ' in result:assert cancel and ' saved=0 ' in result and material.read_bytes()==before,result
            else:assert not refuse and not cancel and ' saved=1 ' in result and ' worlds=2 adopted=2 ' in result,result
            return result
        raise RuntimeError('Material dependency publication remained in backpressure')
    try:
        prepare();driver=NativeDriver(args,evidence,'dependencies');driver.deadline=time.monotonic()+230
        entities={name:hierarchy_author_row(driver,name)[2] for name in ('Cube','Cube (1)','Skybox','Directional Light')}
        driver.wait(lambda:len(material_rows())==2)
        identities=[]
        for image in (image_a,image_b):
            open_file(image.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'登记资产身份'));metadata=Path(str(image)+'.tyemeta')
            driver.wait(lambda:metadata.exists());identities.append(json.loads(metadata.read_text())['assetId'])
        open_file(material.relative_to(project).as_posix())
        edit_source_author(driver,'Shader 项目路径',shader.relative_to(project).as_posix())
        edit_source_author(driver,'BaseColor PNG 项目路径',image_a.relative_to(project).as_posix())
        edit_source_author(driver,'Roughness PNG 项目路径',image_a.relative_to(project).as_posix())
        assert material.read_bytes()==originals[material],'Dependency editing wrote a draft before Save'
        driver.click(settled_source_author_row(driver,'撤销材质修改'));driver.click(settled_source_author_row(driver,'重做材质修改'))
        fault.write_text('cancel');save(cancel=True);fault.write_text('none')
        occupied=bytearray(originals[material]);length=struct.unpack_from('<I',occupied,24)[0];struct.pack_into('<f',occupied,28+length+8+8*4,.35)
        material.write_bytes(occupied);conflict=save(refuse=True)
        assert ' code=content.asset_conflict ' in conflict and material.read_bytes()==occupied,'Dependency save overwrote an external material source'
        material.write_bytes(originals[material])
        stale=save(refuse=True)
        assert ' code=project.author_input_changed ' in stale and material.read_bytes()==originals[material],'Dependency publication replaced an exact original observation after equivalent external rewrite'
        driver.click(settled_source_author_row(driver,'放弃材质草稿并重新载入'))
        edit_source_author(driver,'Shader 项目路径',shader.relative_to(project).as_posix())
        edit_source_author(driver,'BaseColor PNG 项目路径',image_a.relative_to(project).as_posix())
        edit_source_author(driver,'Roughness PNG 项目路径',image_a.relative_to(project).as_posix())
        save(refuse=True)
        image_a.write_bytes(png([(35,220,45,255),(225,210,25,255)]));save()
        assert values()[0]==shader_id and values()[1][0]==(identities[0],'Image') and values()[1][3]==(identities[0],'LinearImage'),'Dependency publication lost persistent Shader or color/data image references'
        driver.wait(lambda:len(material_rows())==2 and all(row['shader']=='0' and int(row['image0']) and int(row['image3']) for row in material_rows().values()))
        edit_source_author(driver,'Shader 项目路径','Source/Assets/Shaders/Standard.shader')
        edit_source_author(driver,'BaseColor PNG 项目路径',image_b.relative_to(project).as_posix());save()
        driver.wait(lambda:all(row['shader']=='1' for row in material_rows().values()))
        assert values()[1][0]==(identities[1],'Image') and all(hierarchy_author_row(driver,name)[2]==entity for name,entity in entities.items()),'A second recipe replacement changed an unrelated entity or lost the new image'
        before={key:row['image0'] for key,row in material_rows().items()};image_b.write_bytes(png([(225,25,205,255),(25,215,235,255)]))
        driver.wait(lambda:all(row['image0']!=before[key] for key,row in material_rows().items()))
        for label in ('BaseColor PNG 项目路径','Roughness PNG 项目路径'):
            driver.click(settled_source_author_row(driver,label));driver.send(5,value=4,modifiers=1024);driver.send(6,value=4)
            driver.send(5,value=42);driver.send(6,value=42);driver.send(5,value=40);driver.send(6,value=40)
            driver.wait(lambda:any(row[5]==label and row[6]=='' for row in driver.rows()))
        save();driver.wait(lambda:all(row['image0']=='0' and row['image3']=='0' for row in material_rows().values()))
        assert all(not int(identity,16) and key=='' for identity,key in (values()[1][0],values()[1][3])),'Clearing material textures retained hidden portable references'
        edit_source_author(driver,'BaseColor PNG 项目路径',image_b.relative_to(project).as_posix())
        edit_source_author(driver,'Roughness PNG 项目路径',image_a.relative_to(project).as_posix());save()
        driver.wait(lambda:all(int(row['image0']) and int(row['image3']) for row in material_rows().values()))
        driver.simulation(0,0);driver.wait(lambda:playback.exists() and 'action=0' in playback.read_text() and 'completed=1' in playback.read_text())
        author_entities=entities;entities={name:hierarchy_author_row(driver,name)[2] for name in author_entities}
        open_file(material.relative_to(project).as_posix())
        edit_source_author(driver,'Shader 项目路径',shader.relative_to(project).as_posix());running=save(refuse=True)
        assert ' code=content.author_mode_running ' in running,'Playing material dependency edit was not rejected before saving: '+running
        driver.click(settled_source_author_row(driver,'放弃材质草稿并重新载入'));driver.simulation(2,2)
        driver.wait(lambda:'action=1' in playback.read_text() and playback.read_text().splitlines()[-1].find('completed=1')>=0)
        entities=author_entities
        assert Path(str(material)+'.tyemeta').read_bytes()==identity_before and source.read_bytes()==originals[source] and world.read_bytes()==originals[world],'Dependency publication rewrote asset identity or content documents'
        quit_host(driver);driver.log.close();driver=None
        prepare();check_authored_content_preview(project,host,evidence/'pixels',prepare)
        print('Existing material dependencies: path edits/undo/redo, queued cancel, external/exact observation conflict, bad PNG refusal with retained source/native members, repaired retry, two Worlds, repeated Shader/texture replacements/removal, new dependency hot refresh, playback refusal, stable identity and cold World/Game=ok')
    except Exception as error:
        log=Path(driver.log.name).read_text(errors='replace')[-10000:] if driver else ''
        events=publication.read_text()[-12000:] if publication.exists() else ''
        raise RuntimeError(f'{error}\nMaterial dependency Host:\n{log}\nPublication:\n{events}') from error
    finally:
        if driver is not None:driver.close()
        for path,data in originals.items():path.write_bytes(data)
        for path in owned:path.unlink(missing_ok=True)
        prepare()


def check_no_world_material_dependencies(project,host,evidence,prepare):
    """Use original material dependency publication without creating a World."""
    evidence.mkdir(parents=True,exist_ok=True)
    manifest=json.loads((project/'.tye/project.json').read_text());settings=json.loads((project/manifest['defaultLaunchProfile']).read_text());root=Path(settings['resources']['assetRoot'])
    material=project/root/'Materials/DependencyEdit.material';shader=project/root/'Shaders/DependencyEdit.shader'
    files=[material,Path(str(material)+'.tyemeta'),shader,Path(str(shader)+'.tyemeta')];assert not any(path.exists() for path in files),'No-World dependency fixture requires exact new asset pairs'
    driver=None;publication=evidence/'publication.log';material_id=uuid.uuid4().hex;shader_id=uuid.uuid4().hex
    original=(Path(__file__).resolve().parents[3]/'templates/EmptyProject/Source/Assets/Materials/DefaultCube.material').read_bytes()
    data=bytearray(original);struct.pack_into('<QQ',data,8,int(shader_id[:16],16),int(shader_id[16:],16));material.parent.mkdir(parents=True,exist_ok=True);material.write_bytes(data)
    files[1].write_text(json.dumps({'schemaVersion':1,'assetId':material_id})+'\n');shader.parent.mkdir(parents=True,exist_ok=True)
    shader.write_bytes((Path(__file__).resolve().parents[3]/'templates/EmptyProject/Source/Assets/Shaders/Standard.shader').read_bytes());files[3].write_text(json.dumps({'schemaVersion':1,'assetId':shader_id})+'\n')
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publication)})
    def open_file(path):
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        parts=path.relative_to(project).parent.parts
        for depth in range(1,len(parts)+1):driver.click(driver.target('Directory:'+'/'.join(parts[:depth]),0))
        driver.click(driver.target('ProjectFile:'+path.relative_to(project).as_posix(),0));driver.click(driver.target('Content drawer',0))
    try:
        for attempt in range(2):
            prepare();driver=NativeDriver(args,evidence,'no-world-'+str(attempt));driver.deadline=time.monotonic()+90;open_file(material)
            if attempt==0:
                alternate=shader.with_name('DependencyOther.shader');alternate_meta=Path(str(alternate)+'.tyemeta');assert not alternate.exists() and not alternate_meta.exists();files.extend([alternate,alternate_meta])
                bytes=bytearray(shader.read_bytes());struct.pack_into('<I',bytes,8,0);alternate.write_bytes(bytes);alternate_id=uuid.uuid4().hex;alternate_meta.write_text(json.dumps({'schemaVersion':1,'assetId':alternate_id})+'\n')
                edit_source_author(driver,'Shader 项目路径',alternate.relative_to(project).as_posix());assert material.read_bytes()==data,'No-World dependency edit saved before explicit publication'
                driver.click(settled_source_author_row(driver,'保存材质'));driver.wait(lambda:publication.exists() and 'phase=4 saved=1 worlds=0 adopted=0' in publication.read_text())
                expected=bytearray(data);struct.pack_into('<QQ',expected,8,int(alternate_id[:16],16),int(alternate_id[16:],16))
                assert material.read_bytes()==expected and json.loads(files[1].read_text())['assetId']==material_id,'No-World dependency publication lost portable values or original identity'
            else:assert source_author_row(driver,'Shader 项目路径')[6]==alternate.relative_to(project).as_posix(),'A new author process lost its saved Shader dependency'
            assert not any(row[5].startswith('World document:') for row in driver.rows()),'No-World dependency publication created a runtime World'
            quit_host(driver);driver.log.close();driver=None
        print('No-World material dependencies: original Static draft, Shader source/identity, explicit publication without Worlds, new-process reopen and clean exit=ok')
    finally:
        if driver is not None:driver.close()
        for path in files:path.unlink(missing_ok=True)
        prepare()


def check_instance_material_dependencies(project,host,evidence,prepare):
    """Load a new Scene that introduces a material/image into an active World."""
    evidence.mkdir(parents=True,exist_ok=True)
    assets=project/'Source/Assets';world=assets/'Worlds/Default.world';profile=project/'.tye/Profiles/Editor.json';originals={path:path.read_bytes() for path in (world,profile)}
    scene=assets/'Scenes/DependencyLoad.scene';material=assets/'Materials/DependencyLoad.material';image=assets/'Textures/DependencyLoad.png'
    owned=[path for source in (scene,material,image) for path in (source,Path(str(source)+'.tyemeta'))];assert not any(path.exists() for path in owned),'Instance dependency fixture requires new exact asset pairs'
    ids=[uuid.uuid4().hex for _ in range(3)]
    candidate=json.loads((assets/'Scenes/Default.scene').read_text())
    candidate['entities']=[row for row in candidate['entities'] if row['name']=='Cube'];candidate['entities'][0]['name']='Dependency Cube'
    for record in candidate['entities'][0]['records']:
        for field in record['fields']:
            if field['kind']=='asset':field['value']={'asset':ids[1],'subresource':'Material'}
    scene.write_text(json.dumps(candidate,ensure_ascii=False,indent=2)+'\n');Path(str(scene)+'.tyemeta').write_text(json.dumps({'schemaVersion':1,'assetId':ids[0]})+'\n')
    data=(assets/'Materials/DefaultCube.material').read_bytes();length=struct.unpack_from('<I',data,24)[0];at=28+length+8+19*4
    for slot in range(6):
        count=struct.unpack_from('<I',data,at+16)[0];end=at+20+count
        if slot==0:data=data[:at]+struct.pack('<QQI',int(ids[2][:16],16),int(ids[2][16:],16),5)+b'Image'+data[end:];end=at+25
        at=end
    material.write_bytes(data);Path(str(material)+'.tyemeta').write_text(json.dumps({'schemaVersion':1,'assetId':ids[1]})+'\n')
    image.parent.mkdir(parents=True,exist_ok=True);image.write_bytes(b'invalid PNG');Path(str(image)+'.tyemeta').write_text(json.dumps({'schemaVersion':1,'assetId':ids[2]})+'\n')
    settings=json.loads(originals[profile]);settings['worlds'][0]['startActive']=True;profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n')
    events=evidence/'instances.log';publication=evidence/'publication.log';trace=evidence/'material.log';driver=None
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2','TYE_TEST_CONTENT_INSTANCE_TRACE':str(events),'TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publication),
            'TYE_TEST_DEFAULT_MATERIAL_TRACE':str(trace),'TYE_TEST_DEFAULT_RECIPE_TRACE':str(evidence/'recipe.log'),'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log')})
    try:
        prepare();driver=NativeDriver(args,evidence,'instance-dependencies');driver.deadline=time.monotonic()+130
        original_entities={name:hierarchy_author_row(driver,name)[2] for name in ('Cube','Cube (1)','Skybox','Directional Light')}
        driver.click(hierarchy_author_row(driver,'内容实例'));row=hierarchy_author_row(driver,'Scene 资产路径');driver.click(row)
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4);driver.send(7,text=scene.relative_to(project).as_posix());driver.send(5,value=40);driver.send(6,value=40)
        def load():
            previous=len(publication.read_text().splitlines()) if publication.exists() else 0
            driver.click(hierarchy_author_row(driver,'装载 Scene'))
            return driver.wait(lambda:next((row for row in reversed(publication.read_text().splitlines()[previous:] if publication.exists() else []) if ' phase=4 ' in row or ' phase=5 ' in row),None))
        refused=load();assert 'saved=0 ' in refused and world.read_bytes()==originals[world] and all(hierarchy_author_row(driver,name)[2]==entity for name,entity in original_entities.items()),'Failed instance resource preparation saved the World or replaced an original member'
        def chunk(kind,data):return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data)&0xffffffff)
        image.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',1,1,8,6,0,0,0))+chunk(b'IDAT',zlib.compress(b'\0\x20\xe0\x40\xff'))+chunk(b'IEND',b''))
        while True:
            adopted=load()
            if ' code=resource.prepare_busy ' in adopted:continue
            assert 'phase=4 saved=1 worlds=1 adopted=1' in adopted,adopted;break
        driver.wait(lambda:len(json.loads(world.read_text())['instances'])==2);hierarchy_author_row(driver,'Dependency Cube')
        assert all(hierarchy_author_row(driver,name)[2]==entity for name,entity in original_entities.items()),'Loading a new material Scene replaced an existing native member'
        driver.wait(lambda:trace.exists() and 'asset='+ids[1] in trace.read_text())
        recipe=evidence/'recipe.log';driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:len(json.loads(world.read_text())['instances'])==1 and recipe.exists() and recipe.read_text().splitlines()[-1].startswith('bound ') and 'materials=1 images=0' in recipe.read_text().splitlines()[-1])
        driver.click(hierarchy_author_row(driver,'重做内容修改'))
        driver.wait(lambda:len(json.loads(world.read_text())['instances'])==2 and recipe.read_text().splitlines()[-1].startswith('bound ') and 'materials=2 images=1' in recipe.read_text().splitlines()[-1])
        driver.click(hierarchy_author_row(driver,'卸载 DependencyLoad（实例 1）'))
        driver.wait(lambda:len(json.loads(world.read_text())['instances'])==1 and 'materials=1 images=0' in recipe.read_text().splitlines()[-1])
        driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:len(json.loads(world.read_text())['instances'])==2 and 'materials=2 images=1' in recipe.read_text().splitlines()[-1])
        assert all(hierarchy_author_row(driver,name)[2]==entity for name,entity in original_entities.items()),'Load/unload history replaced an original native member'
        quit_host(driver);driver.log.close();driver=None
        check_authored_content_preview(project,host,evidence/'pixels',prepare)
        print('Active instance dependencies: new Scene/material/PNG, prepare refusal before World save/native birth, restored retry, unchanged original members, exact World publication, load/unload undo/redo with original binding refresh, bound new resources and cold World/Game=ok')
    except Exception as error:
        log=Path(driver.log.name).read_text(errors='replace')[-10000:] if driver else ''
        text=publication.read_text()[-10000:] if publication.exists() else ''
        raise RuntimeError(f'{error}\nInstance dependencies Host:\n{log}\nPublication:\n{text}') from error
    finally:
        if driver is not None:driver.close()
        for path,data in originals.items():path.write_bytes(data)
        for path in owned:path.unlink(missing_ok=True)
        prepare()


def check_data_asset_authoring(project,host,evidence,prepare):
    """Create/edit an owner-typed data asset without runtime entities."""
    evidence.mkdir(parents=True,exist_ok=True);manifest=json.loads((project/'.tye/project.json').read_text());profile=project/manifest['defaultLaunchProfile'];settings=json.loads(profile.read_text());assets=project/settings['resources']['assetRoot']
    source=assets/'Data/Authoring.tyedata';copied=assets/'Data/AuthoringCopy.tyedata';blocked=assets/'Data/PlaybackBlocked.tyedata';owned=[path for item in (source,copied,blocked) for path in (item,Path(str(item)+'.tyemeta'))];assert not any(path.exists() for path in owned),'Data asset fixture requires unused exact source/metadata pairs'
    driver=None;args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_PLAYBACK_WORLD_TRACE':str(evidence/'playback.log'),'TYE_TEST_WORLD_OPEN_TRACE':str(evidence/'world-open.log'),'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log')})
    type_name='Light';field='Intensity'
    try:
        prepare();driver=NativeDriver(args,evidence,'data-create');driver.deadline=time.monotonic()+100
        edit_source_author(driver,'新数据资产路径',source.relative_to(project).as_posix())
        for page in range(16):
            try:button=source_author_row(driver,'创建数据 '+type_name);break
            except RuntimeError as error:
                if not str(error).startswith('Source author row not visible:'):raise
                driver.click(source_author_row(driver,'下一页数据类型'))
        else:raise RuntimeError('The original project data type catalog was unavailable')
        driver.click(button);driver.wait(lambda:source.exists() and owned[1].exists());source_author_row(driver,'保存数据资产')
        original=source.read_bytes();identity=json.loads(owned[1].read_text())['assetId'];document=json.loads(original)
        assert set(document)=={'schemaVersion','record'} and document['record']['kind']=='component','Shared data asset created an entity/content container'
        edit_source_author(driver,field,'2.75');assert source.read_bytes()==original,'Data field edit wrote before explicit Save'
        driver.click(settled_source_author_row(driver,'撤销数据修改'));driver.click(settled_source_author_row(driver,'重做数据修改'))
        driver.click(settled_source_author_row(driver,'保存数据资产'));driver.wait(lambda:source.read_bytes()!=original)
        edit_source_author(driver,field,'3.25');source.write_bytes(original);driver.click(settled_source_author_row(driver,'保存数据资产'))
        assert source.read_bytes()==original,'Data source conflict overwrote an external edit'
        driver.click(settled_source_author_row(driver,'放弃数据草稿并重新载入'))
        edit_source_author(driver,field,'2.5');driver.click(settled_source_author_row(driver,'保存数据资产'));driver.wait(lambda:source.read_bytes()!=original)
        saved=source.read_bytes();edit_source_author(driver,'新数据资产路径',copied.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'另存数据资产'));driver.wait(lambda:copied.exists() and owned[3].exists())
        assert copied.read_bytes()==saved and json.loads(owned[3].read_text())['assetId']!=identity,'Data Save As lost values or reused the original persistent identity'
        assert not any(row[5].startswith('World document:') for row in driver.rows()),'Data asset authoring created a runtime World'
        quit_host(driver);driver.log.close();driver=None;prepare()
        driver=NativeDriver(args,evidence,'data-reopen');driver.deadline=time.monotonic()+65
        driver.click(driver.target('Content drawer',0));parts=source.relative_to(project).parent.parts
        for count in range(1,len(parts)+1):driver.click(driver.target('Directory:'+'/'.join(parts[:count]),0))
        driver.click(driver.target('ProjectFile:'+source.relative_to(project).as_posix(),0));driver.click(driver.target('Content drawer',0));source_author_row(driver,'保存数据资产')
        assert source.read_bytes()==saved and json.loads(owned[1].read_text())['assetId']==identity,'New-process data asset reopened another identity or changed author values'
        content=next(row for row in settings['worlds'] if row['key']=='main')['content']
        driver.deadline=time.monotonic()+100
        driver.click(driver.target('Content drawer',0));parts=Path(content).parent.parts
        for count in range(1,len(parts)+1):driver.directory('/'.join(parts[:count]))
        for attempt in range(3):
            settled_source_author_row(driver,'ProjectFile:'+content);time.sleep(.35)
            driver.double_click(driver.target('ProjectFile:'+content,0))
            if driver.observe(lambda:any(row[5]=='World document:'+content for row in driver.rows())):break
        else:driver.target('World document:'+content,0)
        driver.click(driver.target('Content drawer',0));driver.simulation(0,0)
        playback=evidence/'playback.log';driver.wait(lambda:playback.exists() and 'action=0' in playback.read_text() and 'completed=1' in playback.read_text())
        driver.click(driver.target('Content drawer',0));parts=source.relative_to(project).parent.parts
        for count in range(1,len(parts)+1):driver.directory('/'.join(parts[:count]))
        driver.click(driver.target('ProjectFile:'+source.relative_to(project).as_posix(),0));driver.click(driver.target('Content drawer',0))
        edit_source_author(driver,field,'3.5')
        driver.click(settled_source_author_row(driver,'保存数据资产'));source_author_row(driver,'停止播放后再保存数据资产；草稿保留')
        assert source.read_bytes()==saved,'Playback allowed a Static data asset write'
        edit_source_author(driver,'新数据资产路径',blocked.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'另存数据资产'))
        source_author_row(driver,'停止播放后再保存数据资产；草稿保留');assert not blocked.exists() and not owned[5].exists(),'Playback allowed creation of a data source/metadata pair'
        driver.click(settled_source_author_row(driver,'放弃数据草稿并重新载入'));driver.simulation(2,2)
        driver.wait(lambda:'action=1' in playback.read_text() and 'completed=1' in playback.read_text().splitlines()[-1])
        quit_host(driver);driver.log.close();driver=None
        print(project.name+': data assets original type defaults/readonly fields, separate portable value/identity, explicit save/undo/redo/conflict/reload, Save As, no World, new-process reopen, original playback write refusal and retirement=ok')
    finally:
        if driver is not None:driver.close()
        for path in owned:path.unlink(missing_ok=True)
        prepare()


def check_nested_prefab_preview(project,host,evidence,prepare,publish_leaf=False,edit_nested=False,world_associations=False,cross_world=False):
    """Run a Scene referencing repeated nested Prefabs through real resource Views."""
    evidence.mkdir(parents=True,exist_ok=True);assets=project/'Source/Assets';source=assets/'Scenes/Default.scene';original=source.read_bytes();leaf=assets/'Prefabs/NestedLeaf.prefab';wrapper=assets/'Prefabs/NestedWrapper.prefab'
    world=assets/'Worlds/Default.world';original_world=world.read_bytes()
    profile=project/'.tye/Profiles/Editor.json';original_profile=profile.read_bytes();second=world.with_name('NestedShared.world');second_metadata=Path(str(second)+'.tyemeta')
    assert not cross_world or not second.exists() and not second_metadata.exists(),'Nested multi-World fixture requires unused exact paths'
    owned=[path for item in (leaf,wrapper) for path in (item,Path(str(item)+'.tyemeta'))];assert not any(path.exists() for path in owned),'Nested preview requires unused exact source/metadata pairs'
    leaf_id,wrapper_id=uuid.uuid4().hex,uuid.uuid4().hex;driver=None
    try:
        leaf.parent.mkdir(parents=True,exist_ok=True);value=json.loads(original);value['kind']='prefab';value['primary']=next(row['id'] for row in value['entities'] if row['name']=='Cube')
        leaf.write_text(json.dumps(value,ensure_ascii=False,indent=2)+'\n');owned[1].write_text(json.dumps({'schemaVersion':1,'assetId':leaf_id})+'\n')
        nested={'schemaVersion':1,'kind':'prefab','primary':'00000000000000200000000000000001','entities':[{'id':'00000000000000200000000000000001','parent':'0'*32,'name':'Assembly','records':[]}],'exemptions':[],
            'prefabs':[{'id':'00000000000000210000000000000001','asset':{'asset':leaf_id,'subresource':''},'overrides':[]}]}
        wrapper.write_text(json.dumps(nested,ensure_ascii=False,indent=2)+'\n');owned[3].write_text(json.dumps({'schemaVersion':1,'assetId':wrapper_id})+'\n')
        scene={'schemaVersion':1,'kind':'scene','entities':[],'exemptions':[],'prefabs':[{'id':f'{34:016x}{index:016x}','asset':{'asset':wrapper_id,'subresource':''},'overrides':[]} for index in (1,2)]}
        source.write_text(json.dumps(scene,ensure_ascii=False,indent=2)+'\n')
        if cross_world:
            other=json.loads(original_world);other['name']='Nested Shared World';direct=copy.deepcopy(other['instances'][0]);direct['id']=uuid.uuid4().hex;direct['asset']={'asset':leaf_id,'subresource':''};direct['overrides']=[];other['instances'].append(direct)
            second.write_text(json.dumps(other,ensure_ascii=False,indent=2)+'\n');second_metadata.write_text(json.dumps({'schemaVersion':1,'assetId':uuid.uuid4().hex})+'\n')
            settings=json.loads(original_profile);settings['worlds'][0]['startActive']=True;settings['worlds'].append({'key':'nested-shared','content':second.relative_to(project).as_posix(),'startActive':True})
            for plugin in settings['enabledPlugins']:
                if 'main' in plugin.get('worlds',[]):plugin['worlds'].append('nested-shared')
            profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n')
        prepare()
        if publish_leaf:
            publication=evidence/'publication.log';content=evidence/'content.log';fault=evidence/'fault.txt'
            args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
                environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publication),'TYE_TEST_CONTENT_PUBLICATION_FAULT_PATH':str(fault),'TYE_TEST_DEFAULT_WORLD_CONTENT_TRACE':str(content),'TYE_TEST_COMPONENT_FIELD_EDITS':str(evidence/'field-events.log'),'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log'),'TYE_TEST_WORLD_OPEN_TRACE':str(evidence/'open.log')})
            if cross_world:args.environment.update(TYE_TEST_STAGE2_EDITOR_STOP_EPOCH='2',TYE_TEST_STAGE2_EDITOR_ACTION_ALL_WORLDS='1')
            driver=NativeDriver(args,evidence,'leaf-source');driver.deadline=time.monotonic()+150
            def open_file(path,double=False):
                if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
                parts=path.relative_to(project).parent.parts
                for depth in range(1,len(parts)+1):driver.directory('/'.join(parts[:depth]))
                label='ProjectFile:'+path.relative_to(project).as_posix()
                if double:
                    for _ in range(3):
                        row=settled_source_author_row(driver,label);time.sleep(.35);driver.double_click(row)
                        if driver.observe(lambda:any(row[5]=='World document:'+path.relative_to(project).as_posix() for row in driver.rows())):break
                else:driver.click(settled_source_author_row(driver,label))
                driver.click(driver.target('Content drawer',0))
            world=project/'Source/Assets/Worlds/Default.world';open_file(world,True);driver.target('World document:'+world.relative_to(project).as_posix(),0)
            def world_rows():
                rows={}
                if content.exists():
                    for row in content.read_text().splitlines():rows[row.split()[0]]=row
                return rows
            initial=driver.wait(lambda:next((row for row in world_rows().values() if 'entities=9 ' in row),None));main_world=initial.split()[0];before_members=initial.split(' members=')[1]
            if cross_world:driver.wait(lambda:len(world_rows())==2 and any('entities=12 ' in row for row in world_rows().values()))
            open_file(leaf);driver.click(settled_source_author_row(driver,'选择实体 Directional Light'));original_leaf=leaf.read_bytes();edit_source_author(driver,'Intensity','2.5')
            assert leaf.read_bytes()==original_leaf,'Nested leaf draft wrote before explicit Save'
            def save(cancel=False,path=leaf):
                while time.monotonic()<driver.deadline:
                    before=path.read_bytes()
                    previous=len(publication.read_text().splitlines()) if publication.exists() else 0
                    if cancel:fault.write_text('cancel\n')
                    driver.click(settled_source_author_row(driver,'保存源资产'))
                    def terminal():
                        rows=publication.read_text().splitlines()[previous:] if publication.exists() else []
                        return next((row for row in reversed(rows) if any(' phase='+str(phase)+' ' in row for phase in (4,5,6))),None)
                    result=driver.wait(terminal);fault.unlink(missing_ok=True)
                    if cancel:
                        assert ' phase=6 ' in result and ' saved=0 ' in result and path.read_bytes()==before,'Queued nested source cancellation saved its source'
                        return
                    if ' phase=5 ' in result:
                        assert ' saved=0 ' in result and path.read_bytes()==before,'Rejected nested source preparation changed its source'
                        if ' code=resource.prepare_busy ' in result:continue
                        raise RuntimeError('Nested leaf publication failed: '+result)
                    expected=2 if cross_world else 1
                    assert ' phase=4 ' in result and f' worlds={expected} ' in result and f' adopted={expected} ' in result,'Nested leaf receipt omitted the dependent author World: '+result
                    return
                raise RuntimeError('Nested leaf publication did not complete through original bounded retries')
            save(True);save()
            def adopted():
                row=world_rows()[main_world];lights=row.split(' lights=')[1].split(' members=')[0]
                values=[float(value) for value in lights.split(',') if value];return row if len(values)==2 and all(abs(value-2.5)<.00001 for value in values) else None
            latest=driver.wait(adopted);assert latest.split(' members=')[1]==before_members,'Nested leaf source adoption replaced original root/child entity identities'
            if cross_world:
                driver.wait(lambda:all(all(abs(float(value)-2.5)<.00001 for value in row.split(' lights=')[1].split(' members=')[0].split(',') if value) for row in world_rows().values()))
            assert json.loads(owned[1].read_text())['assetId']==leaf_id and json.loads(wrapper.read_text())==nested and json.loads(source.read_text())==scene,'Nested leaf source adoption rewrote parent references or identities'
            if edit_nested:
                driver.deadline=time.monotonic()+150
                driver.click(settled_source_author_row(driver,'允许实例独立修改'));save()
                driver.wait(lambda:any(row['entity']==next(entity['id'] for entity in json.loads(leaf.read_text())['entities'] if entity['name']=='Directional Light') for row in json.loads(leaf.read_text())['exemptions']))
                open_file(source);unchanged=source.read_bytes();edit_source_author(driver,'引用 Prefab 路径',source.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'添加 Prefab 引用'))
                source_author_row(driver,'A Prefab reference forms a direct or indirect source cycle.');assert source.read_bytes()==unchanged and len(json.loads(source.read_text())['prefabs'])==2,'Rejected self-cycle changed the original Scene file'
                driver.click(settled_source_author_row(driver,'查看引用成员（引用 1）'));driver.click(settled_source_author_row(driver,'选择嵌套实体 Directional Light'));edit_source_author(driver,'Intensity','3.5')
                assert source.read_bytes()==unchanged,'Nested Inspector field wrote before explicit Save'
                driver.click(settled_source_author_row(driver,'撤销'));driver.click(settled_source_author_row(driver,'重做'));save(path=source)
                def light_values():
                    row=world_rows()[main_world];values=[float(value) for value in row.split(' lights=')[1].split(' members=')[0].split(',') if value];return row,sorted(values)
                driver.wait(lambda:light_values()[1]==[2.5,3.5]);row,_=light_values();assert row.split(' members=')[1]==before_members,'Nested component override adoption replaced original native members'
                refs=json.loads(source.read_text())['prefabs'];assert [len(row['overrides']) for row in refs]==[1,0],'Nested component override affected another reference domain'
                driver.click(settled_source_author_row(driver,'重置嵌套组件覆盖'));save(path=source);driver.wait(lambda:light_values()[1]==[2.5,2.5])
                assert all(not row['overrides'] for row in json.loads(source.read_text())['prefabs']) and leaf.read_bytes()!=original_leaf and json.loads(wrapper.read_text())==nested,'Nested component reset changed its originating sources or retained hidden overrides'
                if world_associations:
                    driver.deadline=time.monotonic()+150
                    driver.click(hierarchy_author_row(driver,'Directional Light'));driver.click(driver.target('Light',2));driver.inspector_row('Intensity')
                    row=driver.inspector_row('Intensity');driver.send(5,value=227,modifiers=1024);driver.click(row);driver.send(6,value=227)
                    driver.send(5,value=4,modifiers=1024);driver.send(6,value=4);driver.send(7,text='4.5');driver.send(5,value=40);driver.send(6,value=40)
                    driver.wait(lambda:light_values()[1]==[2.5,4.5])
                    parent_before=source.read_bytes();wrapper_before=wrapper.read_bytes()
                    def associated(label,history=False):
                        while time.monotonic()<driver.deadline:
                            previous=len(publication.read_text().splitlines())
                            driver.click(hierarchy_author_row(driver,label) if history else driver.inspector_row(label))
                            def terminal():
                                return next((row for row in reversed(publication.read_text().splitlines()[previous:]) if any(' phase='+str(phase)+' ' in row for phase in (4,5,6))),None)
                            result=driver.wait(terminal)
                            if ' phase=5 ' in result and ' code=resource.prepare_busy ' in result:continue
                            expected=2 if cross_world else 1
                            assert ' phase=4 ' in result and ' saved=1 ' in result and f' worlds={expected} adopted={expected} ' in result,'Nested World association did not finish through the original source queue: '+result
                            return
                        raise RuntimeError('Nested World association remained in original preparation backpressure')
                    associated('应用当前组件到所有实例');driver.wait(lambda:light_values()[1]==[4.5,4.5])
                    driver.wait(lambda:not json.loads(world.read_text())['instances'][0]['overrides'])
                    assert source.read_bytes()==parent_before and wrapper.read_bytes()==wrapper_before and not json.loads(world.read_text())['instances'][0]['overrides'],'World ApplyCurrent flattened a parent source or retained its focused override'
                    driver.click(hierarchy_author_row(driver,'内容实例'));associated('撤销内容修改',True);driver.wait(lambda:light_values()[1]==[2.5,4.5])
                    driver.wait(lambda:bool(json.loads(world.read_text())['instances'][0]['overrides']))
                    assert json.loads(world.read_text())['instances'][0]['overrides'],'Nested source undo lost its original focused World override'
                    associated('重做内容修改',True);driver.wait(lambda:light_values()[1]==[4.5,4.5])
                    driver.wait(lambda:not json.loads(world.read_text())['instances'][0]['overrides'])
                    assert source.read_bytes()==parent_before and wrapper.read_bytes()==wrapper_before and not json.loads(world.read_text())['instances'][0]['overrides'],'Nested source redo changed parent sources or retained hidden World overrides'
                    assert light_values()[0].split(' members=')[1]==before_members,'Nested World source/history replaced original ECS entity identities'
                    open_file(source);before_dissolve=source.read_bytes()
                    driver.click(settled_source_author_row(driver,'解散 Prefab 引用并保留成员'))
                    assert source.read_bytes()==before_dissolve,'Nested reference dissolve saved before explicit source publication'
                    driver.click(settled_source_author_row(driver,'撤销'));driver.click(settled_source_author_row(driver,'重做'));save(path=source)
                    driver.wait(lambda:len(json.loads(source.read_text())['prefabs'])==1 and len(json.loads(source.read_text())['entities'])==4)
                    driver.wait(lambda:light_values()[1]==[4.5,4.5])
                    assert light_values()[0].split(' members=')[1]==before_members and wrapper.read_bytes()==wrapper_before,'Dissolving one nested reference lost original members or changed the other source'
            quit_host(driver);driver.log.close();driver=None
        if cross_world:
            profile.write_bytes(original_profile);second.unlink();second_metadata.unlink();prepare()
        check_authored_content_preview(project,host,evidence/'pixels',prepare,True)
        for title in ('world','game'):
            rows=(evidence/'pixels'/(title+'-default-content.log')).read_text().splitlines();assert rows and any('entities=9 ' in row for row in rows),'Nested resource closure did not stage the expected original ECS member count for '+title
            graph=json.loads((evidence/'pixels'/(title+'-graph.json')).read_text());scheduler=graph['scheduler'];assert scheduler['systemHostsComplete'],'Nested graph command directory capture was incomplete'
            names=[row['name'] for group in scheduler['systemHosts'] for row in group['commands']]
            for name in ('DefaultWorld.Seed','DefaultWorld.Initialize','DefaultWorld.Publish','DefaultWorld.RenderPrepare'):assert names.count(name)==1,'Nested instances duplicated an original batch command: '+name
        assert leaf.read_text() and json.loads(owned[1].read_text())['assetId']==leaf_id and json.loads(owned[3].read_text())['assetId']==wrapper_id,'Nested runtime use changed author identities'
        print('Nested Prefab runtime: Scene references two wrappers/leafs, original resource Views, nine mapped ECS members, fixed World graph, cold World/Game and exit=ok')
    finally:
        if driver is not None:driver.close()
        source.write_bytes(original)
        world.write_bytes(original_world)
        if cross_world:
            profile.write_bytes(original_profile);second.unlink(missing_ok=True);second_metadata.unlink(missing_ok=True)
        for path in owned:path.unlink(missing_ok=True)
        prepare()


def check_prefab_primary_authoring(project,host,evidence,prepare):
    """Export explicit members and load/unload independent original-owner Prefabs."""
    evidence.mkdir(parents=True,exist_ok=True);manifest=json.loads((project/'.tye/project.json').read_text());profile=project/manifest['defaultLaunchProfile'];settings=json.loads(profile.read_text());assets=project/settings['resources']['assetRoot']
    source=assets/'Scenes'/'Default.scene';world=project/next(row for row in settings['worlds'] if row['key']=='main')['content']
    prefab=assets/'Prefabs/Explicit.prefab';metadata=Path(str(prefab)+'.tyemeta');assert not prefab.exists() and not metadata.exists(),'Prefab fixture requires unused source/metadata paths'
    originals={path:path.read_bytes() for path in (source,world)};main,extra=('Cube','Cube (1)');original_entities={};driver=None
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_CONTENT_INSTANCE_TRACE':str(evidence/'instances.log'),'TYE_TEST_CONTENT_PUBLICATION_TRACE':str(evidence/'publication.log'),'TYE_TEST_WORLD_OPEN_TRACE':str(evidence/'open.log'),'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log')})
    def open_file(path,double=False):
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        parts=path.relative_to(project).parent.parts
        for depth in range(1,len(parts)+1):driver.directory('/'.join(parts[:depth]))
        label='ProjectFile:'+path.relative_to(project).as_posix()
        if double:
            for attempt in range(3):
                target=settled_source_author_row(driver,label);time.sleep(.35);driver.double_click(target)
                if driver.observe(lambda:any(row[5]=='World document:'+path.relative_to(project).as_posix() for row in driver.rows())):break
        else:driver.click(settled_source_author_row(driver,label))
        driver.click(driver.target('Content drawer',0))
    def routes():return json.loads(world.read_text())['instances']
    def ready():
        path=evidence/'instances.log'
        if not path.exists():return False
        rows=[row for row in path.read_text().splitlines() if row.startswith('snapshot ')]
        return rows and 'can=1 ' in rows[-1] and 'request=0 state=0' in rows[-1]
    try:
        prepare();driver=NativeDriver(args,evidence,'prefab');driver.deadline=time.monotonic()+150
        open_file(source);driver.click(settled_source_author_row(driver,'选择实体 '+main));driver.click(settled_source_author_row(driver,'追加额外成员 '+extra))
        edit_source_author(driver,'新 Prefab 路径',prefab.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'将主实体子树与额外成员另存 Prefab'))
        driver.wait(lambda:prefab.exists() and metadata.exists());value=json.loads(prefab.read_text());identity=json.loads(metadata.read_text())['assetId'];ids={row['name']:row['id'] for row in value['entities']}
        assert value['kind']=='prefab' and value['primary']==ids[main] and len(value['entities'])==2 and {row['name'] for row in value['entities']}=={main,extra},'Prefab export forced explicit external members into a single subtree or lost its primary'
        assert source.read_bytes()==originals[source] and world.read_bytes()==originals[world],'Prefab export changed the original source or World'
        driver.click(settled_source_author_row(driver,'选择实体 '+extra));driver.click(settled_source_author_row(driver,'设为 Prefab 主实体'))
        driver.click(settled_source_author_row(driver,'撤销'));driver.click(settled_source_author_row(driver,'重做'))
        edit_source_author(driver,'名称','Prefab Extra');driver.click(settled_source_author_row(driver,'选择实体 '+main));edit_source_author(driver,'名称','Prefab Main')
        driver.click(settled_source_author_row(driver,'保存源资产'));driver.wait(lambda:json.loads(prefab.read_text())['primary']==ids[extra] and {row['name'] for row in json.loads(prefab.read_text())['entities']}=={'Prefab Main','Prefab Extra'})
        open_file(world,True);driver.target('World document:'+world.relative_to(project).as_posix(),0);driver.wait(ready)
        for name in (main,extra):original_entities[name]=hierarchy_author_row(driver,name)[2]
        driver.click(hierarchy_author_row(driver,'内容实例'));row=hierarchy_author_row(driver,'Scene 资产路径');driver.click(row);driver.send(5,value=4,modifiers=1024);driver.send(6,value=4);driver.send(7,text=prefab.relative_to(project).as_posix());driver.send(5,value=40);driver.send(6,value=40)
        driver.wait(lambda:any(row[5]=='Prefab 资产路径' and row[6]==prefab.relative_to(project).as_posix() for row in driver.rows()))
        baseline=len(routes())
        for count in (1,2):
            driver.click(hierarchy_author_row(driver,'装载 Prefab'));driver.wait(lambda:len(routes())==baseline+count);driver.wait(ready)
        ids_before={row['id'] for row in routes()};driver.click(hierarchy_author_row(driver,'撤销内容修改'));driver.wait(lambda:len(routes())==baseline+1);driver.wait(ready)
        driver.click(hierarchy_author_row(driver,'重做内容修改'));driver.wait(lambda:len(routes())==baseline+2);driver.wait(ready);assert {row['id'] for row in routes()}==ids_before,'Prefab load redo changed persistent instance identity'
        driver.click(hierarchy_author_row(driver,'卸载 Explicit（实例 2）'));driver.wait(lambda:len(routes())==baseline+1);driver.wait(ready)
        assert all(hierarchy_author_row(driver,name)[2]==entity for name,entity in original_entities.items()),'Prefab unload replaced unrelated native entities'
        driver.click(hierarchy_author_row(driver,'撤销内容修改'));driver.wait(lambda:len(routes())==baseline+2);driver.wait(ready)
        driver.click(hierarchy_author_row(driver,'重做内容修改'));driver.wait(lambda:len(routes())==baseline+1);driver.wait(ready)
        assert json.loads(metadata.read_text())['assetId']==identity and source.read_bytes()==originals[source] and json.loads(prefab.read_text())['primary']==ids[extra],'Prefab instance actions rewrote source membership or stable identity'
        quit_host(driver);driver.log.close();driver=None
        (evidence/'prefab-before-cold.json').write_bytes(prefab.read_bytes());(evidence/'world-before-cold.json').write_bytes(world.read_bytes());(evidence/'prefab-metadata-before-cold.json').write_bytes(metadata.read_bytes())
        check_authored_content_preview(project,host,evidence/'pixels',prepare)
        print(project.name+': Prefab primary/explicit external members export, primary undo/redo/save, original source retained, two independent instance loads, selected unload/history and cold World/Game=ok')
    finally:
        if driver is not None:driver.close()
        for path,data in originals.items():path.write_bytes(data)
        prefab.unlink(missing_ok=True);metadata.unlink(missing_ok=True);prepare()


def check_project_settings_authoring(project,host,evidence,prepare):
    """Persist project settings through the original PM revision/file owner."""
    evidence.mkdir(parents=True,exist_ok=True);manifest=project/'.tye/project.json';original=manifest.read_bytes();value=json.loads(original)
    first=value['name']+' 测试🚀';final=value['name']+' 保存🚀';history=value.get('retainHistory',True);driver=None
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1'})
    try:
        prepare();driver=NativeDriver(args,evidence,'settings-edit');driver.deadline=time.monotonic()+90
        edit_source_author(driver,'项目名称',first);assert manifest.read_bytes()==original,'Project name edit wrote before explicit Save'
        driver.click(settled_source_author_row(driver,'保留构建历史'));driver.click(settled_source_author_row(driver,'保存项目设置'))
        driver.wait(lambda:json.loads(manifest.read_text())['name']==first)
        saved=json.loads(manifest.read_text());assert saved['id']==value['id'] and saved['retainHistory']!=history,'Settings changed project identity or lost the history choice'
        edit_source_author(driver,'项目名称',first+' 冲突');manifest.write_bytes(original);driver.click(settled_source_author_row(driver,'保存项目设置'))
        source_author_row(driver,'项目设置保存冲突；文件与草稿保留');assert manifest.read_bytes()==original,'Stale settings overwrote the external manifest'
        driver.click(settled_source_author_row(driver,'放弃项目设置草稿并重新载入'));edit_source_author(driver,'项目名称',final)
        driver.click(settled_source_author_row(driver,'保存项目设置'));driver.wait(lambda:json.loads(manifest.read_text())['name']==final)
        assert not any(row[5].startswith('World document:') for row in driver.rows()),'Project settings created a runtime World'
        quit_host(driver);driver.log.close();driver=None;prepare()
        driver=NativeDriver(args,evidence,'settings-reopen');driver.deadline=time.monotonic()+65
        assert source_author_row(driver,'项目名称')[6]==final,'New-process project settings did not retain the saved display name'
        assert json.loads(manifest.read_text())['id']==value['id'],'New-process settings changed the stable project identity'
        quit_host(driver);driver.log.close();driver=None
        print(project.name+': project settings explicit name/history save, retained identity, conflict/reload/retry, no World and new-process reopen=ok')
    finally:
        if driver is not None:driver.close()
        manifest.write_bytes(original);prepare()


def check_material_world_budget(project,host,evidence,prepare):
    """Reject a source edit before publication when all Scenes exceed Bind capacity."""
    evidence.mkdir(parents=True,exist_ok=True)
    assets=project/'Source/Assets';source=assets/'Scenes/Default.scene';world=assets/'Worlds/Default.world'
    source_before,world_before=source.read_bytes(),world.read_bytes();prefix='Budget-'+uuid.uuid4().hex[:8];owned=[];driver=None
    base=(assets/'Materials/DefaultCube.material').read_bytes();budget_source=assets/'Scenes'/(prefix+'.scene');budget_id=uuid.uuid4().hex
    references=[];paths=[]
    for i in range(16):
        path=assets/'Materials'/(prefix+'-'+str(i)+'.material');meta=Path(str(path)+'.tyemeta');assert not path.exists() and not meta.exists()
        identity=uuid.uuid4().hex;path.write_bytes(base);meta.write_text(json.dumps({'schemaVersion':1,'assetId':identity})+'\n');owned.extend([path,meta]);references.append(identity);paths.append(path)
    document=json.loads(source_before);prototype=next(row for row in document['entities'] if row['name']=='Cube');document['entities']=[];document['exemptions']=[]
    for i in range(15):
        entity=copy.deepcopy(prototype);entity['id']=f'{0x100+i:032x}';entity['name']='Budget Cube '+str(i)
        record=next(row for row in entity['records'] if row['type']=='c061ddca3ff36f50');next(row for row in record['fields'] if row['id']=='0000000000000002')['value']['asset']=references[i];document['entities'].append(entity)
    assert not budget_source.exists() and not Path(str(budget_source)+'.tyemeta').exists()
    budget_source.write_text(json.dumps(document,ensure_ascii=False,indent=2)+'\n');Path(str(budget_source)+'.tyemeta').write_text(json.dumps({'schemaVersion':1,'assetId':budget_id})+'\n');owned.extend([budget_source,Path(str(budget_source)+'.tyemeta')])
    world_value=json.loads(world_before);world_value['instances'].append({'id':uuid.uuid4().hex,'asset':{'asset':budget_id,'subresource':''},'overrides':[]});world.write_text(json.dumps(world_value,ensure_ascii=False,indent=2)+'\n');world_candidate=world.read_bytes()
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_CONTENT_PUBLICATION_TRACE':str(evidence/'publication.log'),'TYE_TEST_DEFAULT_MATERIAL_TRACE':str(evidence/'materials.log')})
    def choose(path):
        driver.click(settled_source_author_row(driver,'选择实体 Cube'))
        # The source is restored between the rejected and corrected attempts.
        driver.click(settled_source_author_row(driver,'Material：Materials/DefaultCube.material'));source_author_row(driver,'取消资源选择')
        label='使用 '+path.relative_to(project).as_posix()
        for _ in range(8):
            try:row=settled_source_author_row(driver,label)
            except RuntimeError:driver.click(settled_source_author_row(driver,'下一页资源'));continue
            driver.click(row);return
        raise RuntimeError('Budget material was not found in its original asset index')
    try:
        prepare();driver=NativeDriver(args,evidence,'budget');driver.deadline=time.monotonic()+180
        driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Worlds'):driver.directory(path)
        for _ in range(2):driver.click(driver.target('ProjectFile:Source/Assets/Worlds/Default.world',0))
        driver.target('Cube',1);driver.wait(lambda:(evidence/'materials.log').exists() and len((evidence/'materials.log').read_text().splitlines())==16)
        identity=hierarchy_author_row(driver,'Cube')[2]
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        driver.directory('Source/Assets');driver.directory('Source/Assets/Scenes')
        driver.click(driver.target('ProjectFile:Source/Assets/Scenes/Default.scene',0));driver.click(driver.target('Content drawer',0))
        choose(paths[15]);driver.click(settled_source_author_row(driver,'保存源资产'))
        driver.wait(lambda:'code=default_world.material_capacity' in (evidence/'publication.log').read_text())
        assert source.read_bytes()==source_before and world.read_bytes()==world_candidate,'Whole-World material capacity refusal published partial content'
        assert hierarchy_author_row(driver,'Cube')[2]==identity,'Whole-World capacity refusal replaced the original entity'
        driver.click(settled_source_author_row(driver,'放弃草稿'));driver.wait(lambda:any(row[5]=='保存源资产' for row in driver.rows()))
        choose(paths[0]);driver.click(settled_source_author_row(driver,'保存源资产'));driver.wait(lambda:'phase=4 saved=1' in (evidence/'publication.log').read_text())
        assert hierarchy_author_row(driver,'Cube')[2]==identity and world.read_bytes()==world_candidate,'Corrected material assignment changed another Scene or the original entity'
        quit_host(driver);driver.log.close();driver=None
        print('World material budget: two Scenes/16 recipes, 17th refusal before source save, original entities/other Scene preserved and corrected existing-asset retry=ok')
    finally:
        if driver is not None:driver.close()
        source.write_bytes(source_before);world.write_bytes(world_before)
        for path in owned:path.unlink(missing_ok=True)
        prepare()


def check_render_asset_creation(project,host,evidence):
    evidence.mkdir(parents=True,exist_ok=True)
    manifest=json.loads((project/'.tye/project.json').read_text());settings=json.loads((project/manifest['defaultLaunchProfile']).read_text());root=Path(settings['resources']['assetRoot'])
    default_shader=project/root/'Shaders/Standard.shader';shader_first=not default_shader.exists()
    material=project/root/'Materials/Created.material';shader=default_shader if shader_first else project/root/'Shaders/Created.shader';selected_material=project/root/'Materials/ShaderSelected.material'
    files=[material,Path(str(material)+'.tyemeta'),shader,Path(str(shader)+'.tyemeta'),selected_material,Path(str(selected_material)+'.tyemeta')]
    assert not any(path.exists() for path in files),'Render asset creation fixture requires unused exact asset paths'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1'})
    driver=NativeDriver(args,evidence,'create');driver.deadline=time.monotonic()+90
    def clear():
        driver.click(driver.target('Content drawer', 0))
        # Clicking the already active root leaves the last asset in the Inspector.
        driver.directory('Source')
        driver.directory('')
        driver.click(driver.target('Content drawer', 0))
    def create_material():
        source_author_row(driver,'新建材质');edit_source_author(driver,'新材质路径',material.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'新建材质'))
        driver.wait(lambda:material.exists() and files[1].exists());source_author_row(driver,material.relative_to(project).as_posix())
    def create_shader():
        source_author_row(driver,'新建 Shader');edit_source_author(driver,'新 Shader 路径',shader.relative_to(project).as_posix());driver.click(settled_source_author_row(driver,'新建 Shader'))
        driver.wait(lambda:shader.exists() and files[3].exists());source_author_row(driver,shader.relative_to(project).as_posix())
    try:
        if shader_first:create_shader();clear();create_material()
        else:create_material();clear();create_shader()
        material_id=json.loads(files[1].read_text())['assetId'];assert len(material_id)==32 and material.read_bytes().startswith(b'TYEM'),'Material creation did not use its portable source and new identity'
        shader_id=json.loads(files[3].read_text())['assetId'];assert len(shader_id)==32 and shader_id!=material_id and shader.read_bytes().startswith(b'TYES'),'Shader creation reused identity or lost its portable program'
        clear();edit_source_author(driver,'新材质路径',selected_material.relative_to(project).as_posix())
        edit_source_author(driver,'Shader 项目路径（留空使用默认）',shader.relative_to(project).as_posix());driver.click(source_author_row(driver,'新建材质'))
        driver.wait(lambda:selected_material.exists() and files[5].exists())
        assert struct.unpack_from('<QQ',selected_material.read_bytes(),8)==(int(shader_id[:16],16),int(shader_id[16:],16)),'New material did not retain its explicitly selected Shader identity'
        assert not any(row[5].startswith('World document:') for row in driver.rows()),'Creating render assets created an unexpected runtime World'
        quit_host(driver)
        print('Render asset creation: no World, real Static creation controls, separate portable sources, paired unique identities and clean exit=ok')
    finally:
        driver.close()
        for path in files:path.unlink(missing_ok=True)


def check_asset_index_navigation(project,host,evidence,prepare=None):
    evidence.mkdir(parents=True,exist_ok=True)
    manifest=json.loads((project/'.tye/project.json').read_text());settings=json.loads((project/manifest['defaultLaunchProfile']).read_text());root=Path(settings['resources']['assetRoot'])
    shader=project/root/'Shaders/Standard.shader';metadata=Path(str(shader)+'.tyemeta');assets=[];fixture_directory=project/root/'IndexFixture';created_directory=not fixture_directory.exists()
    shader_source=shader if shader.exists() else Path(__file__).resolve().parents[3]/'templates/EmptyProject/Source/Assets/Shaders/Standard.shader'
    shader_bytes=shader_source.read_bytes()
    for i in range(12):
        source=project/root/'IndexFixture'/f'Indexed{i:02d}.shader';meta=Path(str(source)+'.tyemeta');assert not source.exists() and not meta.exists(),'Asset index fixture requires new exact source/metadata paths'
        source.parent.mkdir(parents=True,exist_ok=True);source.write_bytes(shader_bytes);meta.write_text(json.dumps({'schemaVersion':1,'assetId':f'{i+1:032x}'})+'\n');assets.extend((source,meta))
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1'})
    driver=None
    try:
        if prepare:prepare()
        driver=NativeDriver(args,evidence,'index');driver.deadline=time.monotonic()+65
        driver.target('新建 Scene')
        driver.click(settled_source_author_row(driver,'资产索引'))
        driver.wait(lambda:any(row[5]=='收起资产索引' for row in driver.rows()))
        first=source_author_row(driver,'打开 '+(root/'IndexFixture/Indexed00.shader').as_posix())[5]
        source_author_row(driver,'下一页资产');driver.click(source_author_row(driver,'下一页资产'))
        later=source_author_row(driver,'打开 '+(root/'IndexFixture/Indexed08.shader').as_posix())
        assert later[5]!=first,'Asset index pagination repeated the first original identity page'
        driver.click(later);source_author_row(driver,'保存 Shader');source_author_row(driver,(root/'IndexFixture/Indexed08.shader').as_posix())
        assert not any(row[5].startswith('World document:') for row in driver.rows()),'Asset index navigation created an unexpected runtime World'
        quit_host(driver)
        print('Asset index: original identity order, bounded pages, next-page copied navigation and no-World Shader author selection=ok')
    finally:
        if driver is not None:driver.close()
        for path in assets:path.unlink(missing_ok=True)
        if created_directory and fixture_directory.is_dir() and not any(fixture_directory.iterdir()):fixture_directory.rmdir()
        if prepare:prepare()


def check_shader_author(project,host,evidence):
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/'Source/Assets/Shaders/Standard.shader';original=source.read_bytes();trace=evidence/'shader-values.log';driver=None
    copied=project/'Source/Assets/Shaders/ShaderCopy.shader';copied_metadata=Path(str(copied)+'.tyemeta')
    assert not copied.exists() and not copied_metadata.exists(),'Shader Save As fixture requires its own new asset pair'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_DEFAULT_MATERIAL_TRACE':str(trace)})
    def open_shader(driver):
        if not any(row[5].startswith('Directory:') for row in driver.rows()):driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Shaders'):driver.click(driver.target('Directory:'+path,0))
        driver.click(driver.target('ProjectFile:Source/Assets/Shaders/Standard.shader',0));driver.target('保存 Shader');driver.click(driver.target('Content drawer',0))
    try:
        driver=NativeDriver(args,evidence,'shader');driver.deadline=time.monotonic()+60;open_shader(driver)
        edit_source_author(driver,'Program','Unlit');assert source.read_bytes()==original,'Shader draft was written before Save'
        driver.click(source_author_row(driver,'撤销 Shader 修改'));driver.wait(lambda:source_author_row(driver,'Program')[6]=='StandardPbr')
        driver.click(source_author_row(driver,'重做 Shader 修改'));driver.wait(lambda:source_author_row(driver,'Program')[6]=='Unlit')
        driver.click(source_author_row(driver,'保存 Shader'));driver.wait(lambda:struct.unpack_from('<I',source.read_bytes(),8)[0]==0)
        quit_host(driver);driver.log.close();driver=None
        driver=NativeDriver(args,evidence,'shader-reopen');driver.deadline=time.monotonic()+65;open_shader(driver)
        assert source_author_row(driver,'Program')[6]=='Unlit','Shader program did not survive a fresh process'
        driver.click(driver.target('Content drawer',0));driver.click(driver.target('Directory:Source/Assets',0));driver.click(driver.target('Directory:Source/Assets/Worlds',0))
        for _ in range(2):driver.click(driver.target('ProjectFile:Source/Assets/Worlds/Default.world',0))
        driver.target('World document:Source/Assets/Worlds/Default.world',0);driver.wait(lambda:trace.exists() and 'shader=0' in trace.read_text())
        open_shader(driver);edit_source_author(driver,'Program','StandardPbr');driver.click(source_author_row(driver,'保存 Shader'))
        driver.wait(lambda:struct.unpack_from('<I',source.read_bytes(),8)[0]==1 and 'shader=1' in trace.read_text())
        saved=source.read_bytes();edit_source_author(driver,'新 Shader 路径','Source/Assets/Shaders/ShaderCopy.shader');driver.click(source_author_row(driver,'另存新 Shader'))
        driver.wait(lambda:copied.exists() and copied_metadata.exists());source_author_row(driver,'Source/Assets/Shaders/ShaderCopy.shader')
        assert copied.read_bytes()==saved and source.read_bytes()==saved and len(json.loads(copied_metadata.read_text())['assetId'])==32,'Shader Save As lost its program, identity or original source'
        driver.click(source_author_row(driver,'另存新 Shader'));source_author_row(driver,'The new render asset or its metadata already exists; both original files are retained.')
        assert copied.read_bytes()==saved and source.read_bytes()==saved,'Shader Save As replaced an occupied source'
        quit_host(driver);driver.log.close();driver=None
        print('Shader author: independent source asset, Static program editing, undo/redo, save/reopen and existing Material live rebinding=ok')
    finally:
        if driver is not None:driver.close()
        source.write_bytes(original)
        copied.unlink(missing_ok=True);copied_metadata.unlink(missing_ok=True)


def check_material_identity_relocation(project,host,evidence,prepare):
    """Move the complete authored material pair and run its stable recipe."""
    evidence.mkdir(parents=True,exist_ok=True)
    manifest=json.loads((project/'.tye/project.json').read_text());profile=project/manifest['defaultLaunchProfile'];original=profile.read_bytes()
    material=project/'Source/Assets/Materials/DefaultCube.material';metadata=Path(str(material)+'.tyemeta')
    renamed=material.with_name('RelocatedDefault.material');renamed_metadata=Path(str(renamed)+'.tyemeta')
    shader=project/'Source/Assets/Shaders/Standard.shader';shader_metadata=Path(str(shader)+'.tyemeta');moved_shader=shader.with_name('RelocatedSurface.shader');moved_shader_metadata=Path(str(moved_shader)+'.tyemeta')
    assert not any(path.exists() for path in (renamed,renamed_metadata,moved_shader,moved_shader_metadata)),'Render asset relocation fixture requires unused exact paths'
    identity=metadata.read_bytes();source=material.read_bytes()
    try:
        material.rename(renamed);metadata.rename(renamed_metadata)
        shader.rename(moved_shader);shader_metadata.rename(moved_shader_metadata)
        settings=json.loads(original);next(row for row in settings['worlds'] if row['key']=='main')['startActive']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n');prepare()
        trace=evidence/'material.log';result=subprocess.run([str(host),'--runtime-config',str(project/'.tye/runtime.json'),'--epochs','8'],
            capture_output=True,text=True,timeout=60,env=dict(os.environ,TYE_SILENT_STARTUP='1',TYE_TEST_DEFAULT_MATERIAL_TRACE=str(trace)))
        (evidence/'host.log').write_text(result.stdout+result.stderr)
        assert result.returncode==0 and trace.exists() and 'roughness=' in trace.read_text(),result.stdout+result.stderr
        assert renamed.read_bytes()==source and renamed_metadata.read_bytes()==identity and not material.exists(),'Material resolution rewrote or recreated a moved asset'
        assert moved_shader.exists() and moved_shader_metadata.exists() and not shader.exists(),'Material dependency resolution recreated its old Shader path'
        print('Material/Shader identity: both source/metadata pairs renamed, unchanged AssetIds/subasset references and eight-epoch render preparation=ok')
    finally:
        if renamed.exists():renamed.rename(material)
        if renamed_metadata.exists():renamed_metadata.rename(metadata)
        if moved_shader.exists():moved_shader.rename(shader)
        if moved_shader_metadata.exists():moved_shader_metadata.rename(shader_metadata)
        profile.write_bytes(original);prepare()


def check_rejected_content_graph(project,host,evidence,prepare):
    """A rejected real graph must return all startup owners without aborting."""
    evidence.mkdir(parents=True,exist_ok=True)
    world=project/'Source/Assets/Worlds/Default.world'
    original=world.read_bytes()
    try:
        document=json.loads(original)
        document['install'].remove('tye.project.workspace.editor')
        document['commandPortDependencies']=[edge for edge in document['commandPortDependencies'] if
            all(edge.get(key)!='tye.project.workspace.editor' for key in ('firstModule','secondModule','activationModule'))]
        # Omitting the direct seed -> structural edge exposes the real access
        # conflict after binding content providers, rather than a parser error.
        document['commandPortDependencies']=[edge for edge in document['commandPortDependencies'] if not
            (edge.get('firstModule')=='tye.project.default_world' and edge.get('secondModule')=='tye.ecs')]
        world.write_text(json.dumps(document,ensure_ascii=False,indent=2)+'\n');prepare()
        result=subprocess.run([str(host),'--runtime-config',str(project/'.tye/runtime.json'),'--epochs','3'],
            capture_output=True,text=True,timeout=40,env=dict(os.environ,TYE_SILENT_STARTUP='1'))
        output=result.stdout+result.stderr
        (evidence/'rejected-graph-host.log').write_text(output)
        assert result.returncode>0 and 'scheduler.ambiguous_access_order' in output,output
        assert 'runtime.host_root_retained' not in output,output
        assert 'terminating' not in output and 'TYE fatal:' not in output,output
    finally:
        world.write_bytes(original);prepare()
    print('Rejected content graph: precise scheduler failure, startup owner cleanup and normal process exit=ok')


def check_content_reload(project,host,evidence,prepare):
    """Exercise real ModuleManager observation, RuntimeControl and DSO restore."""
    evidence.mkdir(parents=True,exist_ok=True)
    profile=project/'.tye/Profiles/Editor.json';world=project/'Source/Assets/Worlds/Default.world'
    originals={path:path.read_bytes() for path in (profile,world)}
    binary=project/'.tye/Build/Modules/tye_project_default_world.dylib';binary_stat=binary.stat()
    events=evidence/'instance-events.log';values=evidence/'content-values.log'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2',
            'TYE_TEST_CONTENT_INSTANCE_TRACE':str(events),'TYE_TEST_DEFAULT_WORLD_CONTENT_TRACE':str(values),
            'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log')})
    driver=None
    try:
        settings=json.loads(originals[profile]);provider=next(row for row in settings['modules'] if row['manifest'].endswith('/tye_project_default_world.dylib.manifest.json'))
        provider['watch']=True;profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n')
        document=json.loads(originals[world]);duplicate=copy.deepcopy(document['instances'][0]);duplicate['id']='13b158e425eb46ae91017ea630386201'
        document['instances'].append(duplicate)
        # Resident typed consumers intentionally reject a provider generation
        # change. This fixture removes the World editor consumer before startup
        # and exercises the provider's actual Capture/Restore independently.
        document['install'].remove('tye.project.workspace.editor')
        document['commandPortDependencies']=[edge for edge in document['commandPortDependencies'] if
            all(edge.get(key)!='tye.project.workspace.editor' for key in ('firstModule','secondModule','activationModule'))]
        document['commandPortDependencies'].append({'firstModule':'tye.project.default_world','firstPort':'tye.project.default_world.seed',
            'secondModule':'tye.ecs','secondPort':'tye.ecs.command.structural_commit','activationModule':'tye.project.default_world'})
        world.write_text(json.dumps(document,ensure_ascii=False,indent=2)+'\n');prepare()
        driver=NativeDriver(args,evidence,'content-reload');driver.deadline=time.monotonic()+70
        driver.wait(lambda:values.exists() and 'entities=7 ' in values.read_text())
        before=values.read_text().splitlines()[0].split(' members=',1)[1]
        author_bytes=world.read_bytes()
        for attempt in range(2):
            # The original watcher observes the replaced file identity/time.
            # The code image remains a valid independently built module.
            temporary=binary.with_name(binary.name+'.reload-candidate')
            try:
                shutil.copyfile(binary,temporary);temporary.replace(binary)
            finally:temporary.unlink(missing_ok=True)
            driver.wait(lambda:len(values.read_text().splitlines())>=attempt+2)
            after=values.read_text().splitlines()[-1].split(' members=',1)[1]
            assert after==before,'Controller reload duplicated, replaced, or detached original entity membership'
            assert world.read_bytes()==author_bytes,'Controller reload rewrote author content'
        rows=values.read_text().splitlines()
        assert len(rows)>=3 and all('entities=7 ' in row for row in rows),'Restored controller lost or duplicated native ECS members'
        driver.wait(lambda:(evidence/'console.log').exists() and (evidence/'console.log').read_text().count('runtime.change_published')>=2)
        quit_host(driver);driver.log.close();driver=None
        print('Native content reload: two code generations with no resident external typed consumers, stable repeated member/EntityRef identities, author files and final source retirement=ok')
    except Exception as error:
        log=Path(driver.log.name).read_text(errors='replace')[-16000:] if driver else ''
        trace=events.read_text() if events.exists() else ''
        console=(evidence/'console.log').read_text()[-18000:] if (evidence/'console.log').exists() else ''
        raise RuntimeError(f'{error}\nReload Host:\n{log}\nContent events:\n{trace}\nConsole:\n{console}') from error
    finally:
        if driver is not None:driver.close()
        for path,data in originals.items():path.write_bytes(data)
        os.utime(binary,ns=(binary_stat.st_atime_ns,binary_stat.st_mtime_ns));prepare()


def check_distinct_scene_instances(project,host,evidence,prepare):
    evidence.mkdir(parents=True,exist_ok=True)
    profile=project/'.tye/Profiles/Editor.json';world=project/'Source/Assets/Worlds/Default.world'
    source=project/'Source/Assets/Scenes/Default.scene';second=source.with_name('Second.scene');metadata=second.with_name(second.name+'.tyemeta')
    originals={path:path.read_bytes() for path in (profile,world)}
    assert not second.exists() and not metadata.exists(),'Distinct Scene fixture must own its new files'
    asset=uuid.uuid4().hex;document=json.loads(source.read_text())
    for entity in document['entities']:
        entity['name']='Second '+entity['name']
        for record in entity['records']:
            for field in record['fields']:
                if field['kind']=='float32' and abs(float(field['value'])-1.2)<.0001:field['value']=2.4
    second.write_text(json.dumps(document,ensure_ascii=False,indent=2)+'\n');metadata.write_text(json.dumps({'schemaVersion':1,'assetId':asset})+'\n')
    events=evidence/'instance-events.log';values=evidence/'values.log'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2',
            'TYE_TEST_CONTENT_INSTANCE_TRACE':str(events),'TYE_TEST_DEFAULT_WORLD_CONTENT_TRACE':str(values)})
    driver=None
    try:
        settings=json.loads(originals[profile]);settings['worlds'][0]['startActive']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n')
        definition=json.loads(originals[world]);route=copy.deepcopy(definition['instances'][0]);route['id']=uuid.uuid4().hex;route['asset']['asset']=asset;route['overrides']=[]
        definition['instances'].append(route);world.write_text(json.dumps(definition,ensure_ascii=False,indent=2)+'\n');prepare()
        driver=NativeDriver(args,evidence,'distinct-scenes');driver.deadline=time.monotonic()+90
        original=hierarchy_author_row(driver,'Directional Light');other=hierarchy_author_row(driver,'Second Directional Light');sky=hierarchy_author_row(driver,'Skybox')
        assert 'Default（实例 1）' in original[6] and 'Second（实例 1）' in other[6] and original[2]!=other[2],'Different Scene assets merged their identities or ownership'
        other_id=other[2];sky_id=sky[2]
        driver.click(hierarchy_author_row(driver,'内容实例'));driver.click(hierarchy_author_row(driver,'卸载 Default（实例 1）'))
        driver.wait(lambda:len(json.loads(world.read_text())['instances'])==1)
        assert json.loads(world.read_text())['instances'][0]['asset']['asset']==asset,'Unloading the first asset removed another Scene route'
        assert hierarchy_author_row(driver,'Second Directional Light')[2]==other_id and hierarchy_author_row(driver,'Skybox')[2]==sky_id,'Unloading Scene A replaced Scene B or World-owned entities'
        driver.wait(lambda:values.exists() and 'entities=4 ' in values.read_text().splitlines()[-1])
        remaining=[float(value) for value in values.read_text().splitlines()[-1].split(' lights=',1)[1].split(' members=',1)[0].strip(',').split(',')]
        assert len(remaining)==1 and abs(remaining[0]-2.4)<.0001,'Scene A unload lost the distinct source values rendered by Scene B'
        quit_host(driver);driver.log.close();driver=None
        print('Native distinct Scenes: two source assets in one World, independent ownership and runtime IDs, A unload preserves B and World content=ok')
    finally:
        if driver is not None:driver.close()
        for path,data in originals.items():path.write_bytes(data)
        second.unlink();metadata.unlink();prepare()


def outline_action(driver,row,label):
    driver.pointer_target(1)
    point=driver.point(row)
    driver.send(1,point)
    driver.send(2,point,value=3)
    driver.send(3,point,value=3)
    action=driver.target(label,1)
    assert action[6]=='enabled', (label,action)
    driver.click(action)


def check_world_member_creation(project,host,evidence,prepare):
    evidence.mkdir(parents=True,exist_ok=True)
    profile=project/'.tye/Profiles/Editor.json';world=project/'Source/Assets/Worlds/Default.world'
    originals={path:path.read_bytes() for path in (profile,world)}
    events=evidence/'instance-events.log'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2',
            'TYE_TEST_CONTENT_INSTANCE_TRACE':str(events),'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log')})
    def member(name):return next((row for row in json.loads(world.read_text())['entities'] if row['name']==name),None)
    driver=None
    try:
        settings=json.loads(originals[profile]);settings['worlds'][0]['startActive']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n');prepare()
        driver=NativeDriver(args,evidence,'world-members');driver.deadline=time.monotonic()+180
        driver.wait(lambda:events.exists() and 'can=1' in events.read_text())
        sky=hierarchy_author_row(driver,'Skybox')[2]
        assert not any(row[5]=='创建 UI Canvas' for row in driver.rows())
        driver.click(driver.target('大纲创建菜单',1))
        assert driver.target('创建 UI Button',1)[6]=='disabled'
        driver.click(hierarchy_author_row(driver,'创建 UI Canvas'));driver.wait(lambda:member('Canvas'))
        canvas=hierarchy_author_row(driver,'Canvas');canvas_identity=canvas[2]
        assert canvas[6]=='World 自有实体','Created UI root was not adopted by its World content owner'
        driver.click(canvas);driver.click(driver.target('大纲创建菜单',1))
        driver.click(hierarchy_author_row(driver,'创建 UI Button'));driver.wait(lambda:member('Button'))
        button=hierarchy_author_row(driver,'Button');button_identity=button[2]
        assert member('Button')['parent']==member('Canvas')['id'] and len(member('Button')['records'])==3,'UI child defaults or persistent parent mapping was lost'
        assert hierarchy_author_row(driver,'Canvas')[2]==canvas_identity and hierarchy_author_row(driver,'Skybox')[2]==sky,'Appending a World member replaced existing runtime identities'
        driver.click(hierarchy_author_row(driver,'内容实例'));driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:not member('Button') and member('Canvas'))
        driver.click(hierarchy_author_row(driver,'重做内容修改'));driver.wait(lambda:member('Button'))
        assert hierarchy_author_row(driver,'Button')[2]!=button_identity and hierarchy_author_row(driver,'Canvas')[2]==canvas_identity,'Creation redo revived an old child generation or replaced its parent'
        driver.click(hierarchy_author_row(driver,'Button'))
        driver.click(driver.inspector_row('添加组件'))
        driver.click(driver.inspector_row('UI Style',0x19002))
        driver.wait(lambda:len(member('Button')['records'])==4)
        driver.click(hierarchy_author_row(driver,'撤销内容修改'));driver.wait(lambda:len(member('Button')['records'])==3)
        driver.click(hierarchy_author_row(driver,'重做内容修改'));driver.wait(lambda:len(member('Button')['records'])==4)
        driver.click(driver.inspector_row('UI Style',0x19002));driver.wait(lambda:len(member('Button')['records'])==3)
        assert hierarchy_author_row(driver,'Canvas')[2]==canvas_identity,'Component membership changed the original parent entity'
        button_identity=hierarchy_author_row(driver,'Button')[2]
        assert not any(row[1]=='2' and row[5] in ('添加 Local Transform','移到 World 根级',
            '删除实体及子树','复制实体及子树','记住为目标父实体') for row in driver.rows())
        outline_action(driver,hierarchy_author_row(driver,'Button'),'添加 Local Transform');driver.wait(lambda:len(member('Button')['records'])==4)
        outline_action(driver,hierarchy_author_row(driver,'Button'),'移除 Local Transform');driver.wait(lambda:len(member('Button')['records'])==3)
        assert hierarchy_author_row(driver,'Button')[2]==button_identity,'Transform membership replaced its current entity'
        driver.click(driver.inspector_row('实体名称'))
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4);driver.send(7,text='RenamedButton');driver.send(5,value=40);driver.send(6,value=40)
        driver.wait(lambda:member('RenamedButton') and not member('Button'))
        assert hierarchy_author_row(driver,'RenamedButton')[2]==button_identity,'Rename replaced the current member identity'
        outline_action(driver,hierarchy_author_row(driver,'RenamedButton'),'移到 World 根级');driver.wait(lambda:member('RenamedButton')['parent']=='00000000000000000000000000000000')
        driver.click(hierarchy_author_row(driver,'Skybox'))
        driver.drag(hierarchy_author_row(driver,'RenamedButton'),hierarchy_author_row(driver,'Canvas'))
        driver.wait(lambda:member('RenamedButton')['parent']==member('Canvas')['id'])
        assert hierarchy_author_row(driver,'RenamedButton')[2]==button_identity and hierarchy_author_row(driver,'Canvas')[2]==canvas_identity,'Reparent replaced unchanged runtime members'
        original_child=member('RenamedButton')
        outline_action(driver,hierarchy_author_row(driver,'Canvas'),'复制实体及子树')
        driver.wait(lambda:member('Canvas (Copy)'))
        copied=member('Canvas (Copy)');children=[row for row in json.loads(world.read_text())['entities'] if row['parent']==copied['id']]
        assert copied['id']!=member('Canvas')['id'] and len(children)==1 and children[0]['id']!=original_child['id'] and children[0]['records']==original_child['records'],'Subtree copy lost component values or reused author identities'
        copied_identity=hierarchy_author_row(driver,'Canvas (Copy)')[2]
        driver.click(hierarchy_author_row(driver,'撤销内容修改'));driver.wait(lambda:not member('Canvas (Copy)'))
        driver.click(hierarchy_author_row(driver,'重做内容修改'));driver.wait(lambda:member('Canvas (Copy)'))
        assert member('Canvas (Copy)')['id']==copied['id'] and hierarchy_author_row(driver,'Canvas (Copy)')[2]!=copied_identity,'Copy redo changed author identity or revived an old runtime generation'
        driver.click(hierarchy_author_row(driver,'撤销内容修改'));driver.wait(lambda:not member('Canvas (Copy)'))
        assert hierarchy_author_row(driver,'Canvas')[2]==canvas_identity and hierarchy_author_row(driver,'RenamedButton')[2]==button_identity,'Subtree copy or undo replaced an original member'
        driver.click(hierarchy_author_row(driver,'Cube'));linked_identity=hierarchy_author_row(driver,'Cube')[2]
        outline_action(driver,hierarchy_author_row(driver,'Cube'),'解散当前实例关联');driver.wait(lambda:not json.loads(world.read_text())['instances'])
        driver.click(hierarchy_author_row(driver,'撤销内容修改'));driver.wait(lambda:len(json.loads(world.read_text())['instances'])==1)
        assert hierarchy_author_row(driver,'Cube')[2]==linked_identity,'Standalone dissolve or its undo replaced the linked member'
        driver.click(hierarchy_author_row(driver,'Canvas'));before_delete=world.read_bytes()
        outline_action(driver,hierarchy_author_row(driver,'Canvas'),'删除实体及子树');driver.click(hierarchy_author_row(driver,'取消删除'))
        assert world.read_bytes()==before_delete,'Cancelling subtree deletion changed persisted content'
        outline_action(driver,hierarchy_author_row(driver,'Canvas'),'删除实体及子树');driver.click(hierarchy_author_row(driver,'确认删除子树'))
        driver.wait(lambda:not member('Canvas') and not member('RenamedButton'))
        assert hierarchy_author_row(driver,'Skybox')[2]==sky,'Subtree deletion changed unrelated World content'
        driver.click(hierarchy_author_row(driver,'撤销内容修改'));driver.wait(lambda:member('Canvas') and member('RenamedButton'))
        assert member('RenamedButton')['parent']==member('Canvas')['id'] and hierarchy_author_row(driver,'Canvas')[2]!=canvas_identity and hierarchy_author_row(driver,'RenamedButton')[2]!=button_identity,'Delete undo revived old runtime identities or lost the parent'
        saved=world.read_bytes();quit_host(driver);driver.log.close();driver=None
        prepare();driver=NativeDriver(args,evidence,'world-members-reopen');driver.deadline=time.monotonic()+45
        assert hierarchy_author_row(driver,'Canvas')[6]=='World 自有实体'
        assert hierarchy_author_row(driver,'RenamedButton')[6]=='World 自有实体' and world.read_bytes()==saved,'World UI hierarchy did not survive a new process'
        quit_host(driver);driver.log.close();driver=None
        print('Native World members: owner defaults, rename/reparent, standalone dissolve, cancel/delete subtree, stable unaffected identities, undo/redo with new generations, save and new-process reopen=ok')
    except Exception as error:
        log=Path(driver.log.name).read_text(errors='replace')[-14000:] if driver else ''
        trace=events.read_text()[-12000:] if events.exists() else ''
        raise RuntimeError(f'{error}\nWorld creation Host:\n{log}\nContent events:\n{trace}') from error
    finally:
        if driver is not None:driver.close()
        for path,data in originals.items():path.write_bytes(data)
        prepare()


def check_world_save_retry(project,host,evidence,prepare,close_pending=False):
    """Keep the real editor live while an adopted override cannot be saved."""
    evidence.mkdir(parents=True,exist_ok=True)
    profile=project/'.tye/Profiles/Editor.json';world=project/'Source/Assets/Worlds/Default.world'
    source=project/'Source/Assets/Scenes/Default.scene'
    originals={path:path.read_bytes() for path in (profile,world,source)}
    mode=world.parent.stat().st_mode&0o777
    events=evidence/'instance-events.log'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2',
            'TYE_TEST_CONTENT_INSTANCE_TRACE':str(events),'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'console.log')})
    driver=None
    try:
        settings=json.loads(originals[profile]);settings['worlds'][0]['startActive']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n');prepare()
        driver=NativeDriver(args,evidence,'world-save-retry');driver.deadline=time.monotonic()+120
        driver.click(hierarchy_author_row(driver,'Directional Light'))
        driver.click(driver.target('Light',2));driver.inspector_row('Intensity')
        # The source folder remains writable. Only the later World override
        # transaction fails, after the original source/native adoption.
        world.parent.chmod(mode&~0o222)
        row=driver.inspector_row('Intensity')
        driver.send(5,value=227,modifiers=1024);driver.click(row);driver.send(6,value=227)
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4)
        driver.send(7,text='3.5');driver.send(5,value=40);driver.send(6,value=40)
        driver.target('应用到所有实例',2)
        driver.click(driver.target('豁免组件，仅修改当前实例',2))
        def pending():
            return events.exists() and any('can=0' in row and 'dirty=1' in row and 'undo=0' in row and 'sourceCode=project.' in row for row in events.read_text().splitlines())
        driver.wait(pending)
        assert json.loads(source.read_text())['exemptions'] and not json.loads(world.read_text())['instances'][0]['overrides'],'Source adoption lost its separate unsaved World responsibility'
        driver.wait(lambda:float(driver.inspector_row('Intensity')[6])==3.5)
        driver.click(hierarchy_author_row(driver,'内容实例'))
        # More real input must still be consumed while the World save retries.
        driver.click(hierarchy_author_row(driver,'收起内容实例'))
        if close_pending:
            driver.send(9)
            driver.click(driver.target('返回编辑',0))
            assert driver.process.poll() is None and not json.loads(world.read_text())['instances'][0]['overrides'],'Exit negotiation dropped the live World or overwrote its refused file'
        world.parent.chmod(mode)
        driver.wait(lambda:len(json.loads(world.read_text())['instances'][0]['overrides'])==1)
        driver.wait(lambda:any('can=1' in row and 'dirty=0' in row and 'undo=1' in row for row in events.read_text().splitlines()))
        assert any(field.get('kind')=='float32' and float(field['value'])==3.5 for override in json.loads(world.read_text())['instances'][0]['overrides'] for field in override['record']['fields'])
        quit_host(driver);driver.log.close();driver=None
        print('Native World save retry: source/native adoption, copied error and blocked author admission, live editor/exit cancellation, original file preserved, retry and deferred history commit=ok')
    except Exception as error:
        log=Path(driver.log.name).read_text(errors='replace')[-12000:] if driver else ''
        trace=events.read_text()[-12000:] if events.exists() else ''
        raise RuntimeError(f'{error}\nWorld save Host:\n{log}\nCopied content state:\n{trace}') from error
    finally:
        world.parent.chmod(mode)
        if driver is not None:driver.close()
        for path,data in originals.items():path.write_bytes(data)
        prepare()


def check_instance_actions(project,host,evidence,prepare):
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/'Source/Assets/Scenes/Default.scene';world=project/'Source/Assets/Worlds/Default.world'
    originals={path:path.read_bytes() for path in (source,world)}
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2',
            'TYE_TEST_CONTENT_INSTANCE_TRACE':str(evidence/'instance-events.log'),'TYE_TEST_CONTENT_PUBLICATION_TRACE':str(evidence/'publication.log'),'TYE_TEST_COMPONENT_FIELD_EDITS':str(evidence/'fields.log')})
    driver=None
    completed_operations=0
    def instances():return json.loads(world.read_text())['instances']
    def wait_finished():
        nonlocal completed_operations
        completed_operations+=1
        def finished():
            path=evidence/'instance-events.log'
            if not path.exists():return False
            snapshots=[line for line in path.read_text().splitlines() if line.startswith('snapshot ')]
            return snapshots and sum('state=2 ' in line for line in snapshots)>=completed_operations and 'can=1 ' in snapshots[-1] and 'request=0 state=0' in snapshots[-1]
        driver.wait(finished)
    try:
        driver=NativeDriver(args,evidence,'instance-actions');driver.deadline=time.monotonic()+100
        driver.click(hierarchy_author_row(driver,'内容实例'))
        driver.click(hierarchy_author_row(driver,'装载 Scene'))
        driver.wait(lambda:len(instances())==2);wait_finished()
        persistent_ids={row['id'] for row in instances()}
        driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:len(instances())==1);wait_finished()
        driver.click(hierarchy_author_row(driver,'重做内容修改'))
        driver.wait(lambda:len(instances())==2);wait_finished()
        assert {row['id'] for row in instances()}==persistent_ids,'Load redo replaced the persistent instance identity'
        driver.click(hierarchy_author_row(driver,'卸载 Default（实例 2）'))
        driver.wait(lambda:len(instances())==1);wait_finished()
        driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:len(instances())==2);wait_finished()
        driver.click(hierarchy_author_row(driver,'重做内容修改'))
        driver.wait(lambda:len(instances())==1);wait_finished()
        driver.click(hierarchy_author_row(driver,'卸载 Default（实例 1）'))
        driver.wait(lambda:not instances());wait_finished()
        assert len(json.loads(world.read_text())['entities'])==1,'Scene unload removed the World-owned environment'
        driver.click(hierarchy_author_row(driver,'装载 Scene'))
        driver.wait(lambda:len(instances())==1);wait_finished()
        light=hierarchy_author_row(driver,'Directional Light')
        assert 'Default（实例 1）' in light[6],'Hierarchy did not show the loaded Scene ownership'
        driver.click(light);driver.click(driver.target('Light',2))
        row=driver.inspector_row('Intensity')
        driver.send(5,value=227,modifiers=1024);driver.click(row);driver.send(6,value=227)
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4)
        driver.send(7,text='3.5');driver.send(5,value=40);driver.send(6,value=40)
        driver.click(driver.target('豁免组件，仅修改当前实例',2))
        driver.wait(lambda:len(instances()[0]['overrides'])==1)
        driver.wait(lambda:(path:=evidence/'instance-events.log').exists() and (rows:=[row for row in path.read_text().splitlines() if row.startswith('snapshot ')]) and 'can=1 ' in rows[-1])
        driver.click(settled_source_author_row(driver,'重置当前组件为源值'))
        driver.wait(lambda:not instances()[0]['overrides'])
        driver.wait(lambda:any(row[5]=='Intensity' and abs(float(row[6])-1.2)<.00001 for row in driver.rows()))
        driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:len(instances()[0]['overrides'])==1);wait_finished()
        driver.click(hierarchy_author_row(driver,'重做内容修改'))
        driver.wait(lambda:not instances()[0]['overrides']);wait_finished()
        assert json.loads(source.read_text())['exemptions'],'Reset removed the source exemption instead of resetting its local override'
        quit_host(driver);driver.log.close();driver=None
        print('Native instance input: repeated load, selected unload, empty World preservation, stable author IDs through undo/redo, ownership and component inheritance reset history=ok')
    except Exception as error:
        log=Path(driver.log.name).read_text(errors='replace')[-16000:] if driver else ''
        targets='\n'.join('|'.join(row) for row in driver.rows()) if driver else ''
        events=(evidence/'instance-events.log').read_text() if (evidence/'instance-events.log').exists() else ''
        raise RuntimeError(f'{error}\nInstance Host:\n{log}\nEvents:\n{events}\nTargets:\n{targets}') from error
    finally:
        if driver is not None:
            if driver.process.poll() is None:
                driver.process.terminate()
                try:driver.process.wait(timeout=5)
                except subprocess.TimeoutExpired:driver.process.kill();driver.process.wait()
            driver.log.close()
        for path,data in originals.items():path.write_bytes(data)
        prepare()


def check_shared_source_publication(project,host,evidence,prepare):
    """Publish through the real Static command and original two-World owners."""
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/'Source/Assets/Scenes/Default.scene'
    world=project/'Source/Assets/Worlds/Default.world'
    profile=project/'.tye/Profiles/Editor.json'
    second=world.with_name('SharedSource.world')
    metadata=Path(str(second)+'.tyemeta')
    assert not second.exists() and not metadata.exists(),'Shared-source fixture target already exists'
    originals={path:path.read_bytes() for path in (source,world,profile)}
    driver=None
    trace=evidence/'world-content.log'
    publication=evidence/'publication.log'
    args=SimpleNamespace(project=project,host=host,
        start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1',
            'TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2',
            'TYE_TEST_STAGE2_EDITOR_ACTION_ALL_WORLDS':'1',
            'TYE_TEST_DEFAULT_WORLD_CONTENT_TRACE':str(trace),
            'TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publication)})
    def write(path,value):path.write_text(json.dumps(value,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    def lines(path):return path.read_text().splitlines() if path.exists() else []
    def snapshot():
        values={}
        for line in lines(trace):
            fields=dict(field.split('=',1) for field in line.split())
            values[fields['world']]=(int(fields['entities']),sorted(float(x) for x in fields['lights'].split(',') if x))
        return sorted(values.values())
    def latest():return lines(publication)[-1] if lines(publication) else ''
    def content_row(label):
        return source_author_row(driver,label)
    def edit_content(label,value):
        edit_source_author(driver,label,value)
    try:
        content=json.loads(originals[source]);light=content['entities'][0]
        record=next(row for row in light['records'] if row['type']=='23a6530c2e0a1180')
        content['exemptions']=[{'entity':light['id'],'component':record['type']}]
        write(source,content)
        main=json.loads(originals[world]);other=copy.deepcopy(main)
        repeated=copy.deepcopy(main['instances'][0]);repeated['id']='13b158e425eb46ae91017ea630386201'
        main['instances'].append(repeated);write(world,main)
        local=copy.deepcopy(record)
        next(field for field in local['fields'] if field['id']=='0000000000000003')['value']=7.5
        other['name']='Shared Source World'
        other['instances'][0]['overrides']=[{'entity':light['id'],'record':local}]
        write(second,other);write(metadata,{'schemaVersion':1,'assetId':'4a5dbb1f207143458f4a0b0d19e2a012'})
        settings=json.loads(originals[profile])
        for plugin in settings['enabledPlugins']:
            if 'main' in plugin.get('worlds',[]):plugin['worlds'].append('shared')
        settings['worlds'].append({'key':'shared','content':'Source/Assets/Worlds/SharedSource.world','startActive':True})
        write(profile,settings);prepare()
        driver=NativeDriver(args,evidence,'shared-source');driver.deadline=time.monotonic()+100
        driver.wait(lambda:len(snapshot())==2)
        initial=snapshot()
        assert initial==[(4,[7.5]),(7,[1.20000005,1.20000005])],initial
        driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Scenes'):
            driver.click(driver.target('Directory:'+path,0))
        driver.click(driver.target('ProjectFile:Source/Assets/Scenes/Default.scene',0))
        driver.target('保存源资产');driver.click(driver.target('Content drawer',0))
        edit_content('Intensity','2.5')
        driver.click(content_row('保存源资产'))
        driver.wait(lambda:'phase=4 saved=1 worlds=2 adopted=2' in latest())
        driver.wait(lambda:snapshot()==[(4,[7.5]),(7,[2.5,2.5])])
        saved=source.read_bytes();saved_worlds=(world.read_bytes(),second.read_bytes())
        # Remove the exemption used only by the second World. The first World
        # prepares successfully; the second must reject before source publish.
        exemption=content_row('允许实例独立修改')
        driver.click(exemption)
        driver.click(content_row('保存源资产'))
        driver.wait(lambda:'phase=5 saved=0' in latest() and 'content.override_conflict' in latest())
        driver.wait(lambda:'impacts=1' in latest())
        impact_section=source_author_row(driver,'上次保存受影响实例')
        assert '1 个实例' in impact_section[6],'Source rejection did not copy the affected-instance report into the actual Inspector'
        assert source.read_bytes()==saved and (world.read_bytes(),second.read_bytes())==saved_worlds,'Rejected source save changed author files'
        assert snapshot()==[(4,[7.5]),(7,[2.5,2.5])],'Second World rejection changed live author values'
        # The rejected candidate releases every original owner claim, so the
        # same draft can restore the exemption and successfully publish again.
        driver.click(content_row('允许实例独立修改'))
        edit_content('Intensity','3.5');driver.click(content_row('保存源资产'))
        driver.wait(lambda:'phase=4 saved=1 worlds=2 adopted=2' in latest())
        driver.wait(lambda:snapshot()==[(4,[7.5]),(7,[3.5,3.5])])
        edit_content('Intensity','4.5')
        external=json.loads(source.read_text());external['entities'][0]['name']='External Light'
        write(source,external);external_bytes=source.read_bytes()
        driver.click(content_row('保存源资产'))
        driver.wait(lambda:'phase=5 saved=0' in latest() and 'content.source_conflict' in latest())
        assert source.read_bytes()==external_bytes,'An older draft overwrote a later source revision'
        assert content_row('Intensity')[6]=='4.5','A save conflict discarded the pending author draft'
        driver.click(content_row('放弃草稿并重新载入'))
        driver.wait(lambda:content_row('Intensity')[6]=='3.5')
        edit_content('Intensity','4.5');driver.click(content_row('保存源资产'))
        driver.wait(lambda:'phase=4 saved=1 worlds=2 adopted=2' in latest())
        driver.wait(lambda:snapshot()==[(4,[7.5]),(7,[4.5,4.5])])
        driver.click(driver.target('Content drawer',0))
        driver.directory('Source/Assets')
        driver.directory('Source/Assets/Worlds')
        shared_file='ProjectFile:Source/Assets/Worlds/SharedSource.world'
        for _ in range(2):driver.click(driver.target(shared_file,0))
        driver.target('World document:Source/Assets/Worlds/SharedSource.world',0)
        driver.click(driver.target('World document:Source/Assets/Worlds/SharedSource.world',0))
        driver.click(hierarchy_author_row(driver,'External Light'))
        driver.click(driver.target('Light',2))
        driver.wait(lambda:float(driver.inspector_row('Intensity')[6])==7.5)
        driver.click(driver.inspector_row('应用当前组件到所有实例'))
        driver.wait(lambda:snapshot()==[(4,[7.5]),(7,[7.5,7.5])])
        driver.click(hierarchy_author_row(driver,'内容实例'))
        driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:snapshot()==[(4,[7.5]),(7,[4.5,4.5])])
        driver.wait(lambda:len(json.loads(second.read_text())['instances'][0]['overrides'])==1)
        driver.click(hierarchy_author_row(driver,'重做内容修改'))
        driver.wait(lambda:snapshot()==[(4,[7.5]),(7,[7.5,7.5])])
        driver.wait(lambda:not json.loads(second.read_text())['instances'][0]['overrides'])
        quit_host(driver);driver.log.close();driver=None
        print('Shared source publication: two Worlds, repeated instances, local override, pre-publication rejection, revision conflict, focused apply/undo/redo across all Worlds and final owner cleanup=ok')
    except Exception as error:
        log=Path(driver.log.name).read_text(errors='replace')[-12000:] if driver else ''
        targets='\n'.join('|'.join(row) for row in driver.rows()) if driver else ''
        raise RuntimeError(f'{error}\nWorld values:\n'+ '\n'.join(lines(trace))+ '\nPublication:\n'+ '\n'.join(lines(publication))+f'\nHost:\n{log}\nTargets:\n{targets}') from error
    finally:
        if driver is not None:
            if driver.process.poll() is None:
                driver.process.terminate()
                try:driver.process.wait(timeout=5)
                except subprocess.TimeoutExpired:driver.process.kill();driver.process.wait()
            driver.log.close()
        for path,data in originals.items():path.write_bytes(data)
        for path in (second,metadata):path.unlink(missing_ok=True)
        prepare()


def check_producer_source_validation(project,host,evidence):
    evidence.mkdir(parents=True,exist_ok=True)
    manifest=json.loads((project/'.tye/project.json').read_text())
    settings=json.loads((project/manifest['defaultLaunchProfile']).read_text())
    assert not any(row.get('startActive',False) for row in settings['worlds']),'Producer source validation requires its declared no-World launch profile; configure that fixture first'
    source=project/'Source/Assets/Scenes/Default.scene';original=source.read_bytes()
    fault=evidence/'outgoing-fault.txt';fault.write_text('none\n')
    publications=evidence/'publication.log';admission=evidence/'admission.log'
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_CONTENT_PUBLICATION_FAULT_PATH':str(fault),
            'TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publications),'TYE_TEST_CONTENT_ADMISSION_TRACE':str(admission)})
    driver=NativeDriver(args,evidence,'producer-source-validation');driver.deadline=time.monotonic()+100
    try:
        driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Scenes'):driver.directory(path)
        driver.click(driver.target('ProjectFile:Source/Assets/Scenes/Default.scene',0));driver.target('保存源资产')
        driver.click(driver.target('Content drawer',0));edit_source_author(driver,'名称','ValidatedSourceDraft')
        for mode,code in [('type','content.type_missing'),('schema','content.schema_mismatch'),('name','content.document_invalid')]:
            fault.write_text(mode+'\n');driver.click(source_author_row(driver,'保存源资产'))
            driver.wait(lambda:publications.exists() and f'code={code} ' in publications.read_text())
            assert source.read_bytes()==original,'Host source publication accepted invalid outgoing bytes after caller validation'
            assert source_author_row(driver,'名称')[6]=='ValidatedSourceDraft','Rejected producer validation replaced the caller draft'
        fault.write_text('cancel\n');driver.click(source_author_row(driver,'保存源资产'))
        driver.wait(lambda:publications.exists() and 'phase=6 saved=0' in publications.read_text())
        assert source.read_bytes()==original and source_author_row(driver,'名称')[6]=='ValidatedSourceDraft','Cancelling the queued original source request wrote files or replaced the pending draft'
        cancelled=publications.read_text().count('phase=6 saved=0')
        fault.write_text('admission\n');driver.click(source_author_row(driver,'保存源资产'))
        driver.wait(lambda:admission.exists() and 'refused=1' in admission.read_text())
        report=admission.read_text().splitlines()[-1];accepted=int(report.split()[0].split('=')[1]);code=report.split('code=',1)[1]
        assert 1<=accepted<=16 and (code=='content.publish_capacity' or 'budget' in code),report
        driver.wait(lambda:publications.read_text().count('phase=6 saved=0')>=cancelled+accepted)
        assert source.read_bytes()==original and source_author_row(driver,'名称')[6]=='ValidatedSourceDraft','Admission rejection or draining cancelled requests changed the source or author draft'
        fault.write_text('none\n');driver.click(source_author_row(driver,'保存源资产'))
        driver.wait(lambda:json.loads(source.read_text())['entities'][0]['name']=='ValidatedSourceDraft')
        assert not any(row[5].startswith('World document:') for row in driver.rows()),'Source producer validation required a fake World'
        quit_host(driver)
        print('Native producer validation: post-caller unknown type/schema/name rejected, queued cancellation retains original files/draft, corrected retry reuses capacity with no World=ok')
    finally:
        driver.close();source.write_bytes(original)


def check_source_exit_prompt(project,host,evidence,prepare=None):
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/'Source/Assets/Scenes/Default.scene';original=source.read_bytes()
    profile=project/'.tye/Profiles/Editor.json';profile_before=profile.read_bytes()
    binary=project/'.tye/Build/Modules/tye_project_workspace_editor.dylib';binary_stat=binary.stat()
    console=evidence/'source-author-console.log'
    if prepare:
        settings=json.loads(profile_before);next(row for row in settings['modules'] if row['manifest'].endswith('/tye_project_workspace_editor.dylib.manifest.json'))['watch']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n');prepare()
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_PROJECT_CONSOLE_TRACE':str(console)})
    driver=NativeDriver(args,evidence,'source-unsaved-exit')
    try:
        driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Scenes'):driver.directory(path)
        driver.click(driver.target('ProjectFile:Source/Assets/Scenes/Default.scene',0));driver.target('保存源资产')
        driver.click(driver.target('Content drawer',0));driver.click(source_author_row(driver,'名称'))
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4);driver.send(7,text='UnsavedSourceEntity')
        # Do not press Enter: closing must first finish the original active edit.
        driver.send(9);driver.click(driver.target('返回编辑',0))
        driver.wait(lambda:source_author_row(driver,'名称')[6]=='UnsavedSourceEntity')
        assert source.read_bytes()==original,'Unsaved source draft bypassed Save'
        if prepare:
            replacement=binary.with_name(binary.name+'.author-reload')
            try:shutil.copyfile(binary,replacement);replacement.replace(binary)
            finally:replacement.unlink(missing_ok=True)
            driver.wait(lambda:console.exists() and ('content.author_draft_busy' in console.read_text() or 'Save or discard the source draft' in console.read_text()))
            assert source.read_bytes()==original and (source_author_row(driver,'名称') or ['']*7)[6]=='UnsavedSourceEntity','Source code replacement discarded an unsaved draft'
        driver.send(9);driver.click(driver.target('返回编辑',0))
        driver.wait(lambda:(source_author_row(driver,'名称') or ['']*7)[6]=='UnsavedSourceEntity')
        assert driver.process.poll() is None and source.read_bytes()==original,'Cancel exit lost the author draft or wrote the source'
        quit_host(driver)
        assert source.read_bytes()==original,'Explicit discard exit published the abandoned source draft'
        print('Native unsaved source: reload refusal preserves draft/no World, exit cancel, explicit discard and original file retained=ok')
    finally:
        driver.close();profile.write_bytes(profile_before);os.utime(binary,ns=(binary_stat.st_atime_ns,binary_stat.st_mtime_ns))
        if prepare:prepare()


def check_source_editor(project,host,evidence):
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/'Source/Assets/Scenes/Default.scene'
    original=source.read_bytes()
    args=SimpleNamespace(project=project,host=host,
        start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1'})
    def open_source(driver):
        driver.click(driver.target('Content drawer',0))
        for path in ('Source','Source/Assets','Source/Assets/Scenes'):
            driver.directory(path)
        driver.click(driver.target('ProjectFile:Source/Assets/Scenes/Default.scene',0))
        driver.target('保存源资产')
        driver.click(driver.target('Content drawer',0))
        if any(row[5].startswith('World document:') for row in driver.rows()):
            raise RuntimeError('Opening a Scene source created a runtime World')
    def name(driver):
        return source_author_row(driver,'名称')
    driver=None
    try:
        for attempt in range(2):
            driver=NativeDriver(args,evidence,'source-'+str(attempt))
            driver.deadline=time.monotonic()+45
            open_source(driver)
            if attempt==0:
                row=driver.wait(lambda:name(driver));previous=row[6]
                driver.click(row)
                driver.send(5,value=4,modifiers=1024);driver.send(6,value=4)
                driver.send(7,text='AuthoredEntity');driver.send(5,value=40);driver.send(6,value=40)
                driver.wait(lambda:(name(driver) or ['']*7)[6]=='AuthoredEntity')
                assert source.read_bytes()==original,'A draft edit wrote the source before Save'
                driver.click(source_author_row(driver,'撤销'))
                driver.wait(lambda:(name(driver) or ['']*7)[6]==previous)
                driver.click(source_author_row(driver,'重做'))
                driver.wait(lambda:(name(driver) or ['']*7)[6]=='AuthoredEntity')
                edit_source_author(driver,'新实体名称','NewMember')
                driver.click(source_author_row(driver,'新建根实体'))
                driver.click(source_author_row(driver,'添加 Transform'))
                driver.click(source_author_row(driver,'复制实体子树'))
                driver.wait(lambda:source_author_row(driver,'名称')[6]=='NewMember (Copy)')
                driver.click(source_author_row(driver,'撤销'));driver.wait(lambda:source_author_row(driver,'名称')[6]=='AuthoredEntity')
                driver.click(source_author_row(driver,'重做'));driver.click(source_author_row(driver,'选择实体 NewMember (Copy)'))
                driver.wait(lambda:source_author_row(driver,'名称')[6]=='NewMember (Copy)')
                driver.click(source_author_row(driver,'撤销'));driver.click(source_author_row(driver,'选择实体 NewMember'))
                assert source.read_bytes()==original,'A structural draft edit wrote the source before Save'
                driver.click(source_author_row(driver,'保存源资产'))
                driver.wait(lambda:json.loads(source.read_text())['entities'][0]['name']=='AuthoredEntity')
                added=next(entity for entity in json.loads(source.read_text())['entities'] if entity['name']=='NewMember')
                assert len(added['records'])==1 and len(added['records'][0]['fields'])==10,'New member did not retain its owner-provided default Transform'
                saved_source=source.read_bytes()
                edit_source_author(driver,'新 Scene 路径','Other/Unresolvable.scene')
                driver.click(source_author_row(driver,'新建 Scene'))
                source_author_row(driver,"Choose a file inside this project's committed asset root.")
                assert not (project/'Other/Unresolvable.scene').exists() and not (project/'Other/Unresolvable.scene.tyemeta').exists() and source.read_bytes()==saved_source,'Rejected asset path published an orphan or changed the open source'
                new_path='Source/Assets/Scenes/UndoNew.scene';new_source=project/new_path;new_metadata=Path(str(new_source)+'.tyemeta')
                assert not new_source.exists() and not new_metadata.exists()
                edit_source_author(driver,'新 Scene 路径',new_path);driver.click(source_author_row(driver,'新建 Scene'))
                driver.wait(lambda:new_source.exists() and new_metadata.exists());new_id=json.loads(new_metadata.read_text())['assetId']
                driver.click(source_author_row(driver,'撤销'));driver.wait(lambda:not new_source.exists() and not new_metadata.exists())
                driver.click(source_author_row(driver,'重做'));driver.wait(lambda:new_source.exists() and new_metadata.exists())
                assert json.loads(new_metadata.read_text())['assetId']==new_id,'Source creation redo assigned a new persistent asset identity'
                driver.click(source_author_row(driver,'撤销'));driver.wait(lambda:not new_source.exists() and not new_metadata.exists())
            else:
                driver.wait(lambda:(name(driver) or ['']*7)[6]=='AuthoredEntity')
            quit_host(driver);driver.log.close();driver=None
        print('Static content author: no World, native field/structure input, owner defaults, dirty draft, undo/redo, save, fresh-process reopen and exit=ok')
    except Exception as error:
        if driver is not None:
            driver.log.flush()
            log=Path(driver.log.name).read_text(errors='replace')[-12000:]
            targets='\n'.join('|'.join(row) for row in driver.rows()[:50])
            raise RuntimeError(f'{error}\nNative source author log:\n{log}\nTargets:\n{targets}') from error
        raise
    finally:
        if driver is not None:
            if driver.process.poll() is None:
                driver.process.terminate()
                try:driver.process.wait(timeout=5)
                except subprocess.TimeoutExpired:driver.process.kill();driver.process.wait()
            driver.log.close()
        source.write_bytes(original)


def check_script_source_defaults(project,host,evidence,source_path,script_name,script_type):
    """Use a test-owned project copy: add a script through the real source UI."""
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/source_path;original=source.read_bytes()
    def count():
        return sum(record['type']==script_type for entity in json.loads(source.read_text())['entities'] for record in entity['records'])
    initial=count()
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1',
            'TYE_TEST_PROJECT_CONSOLE_TRACE':str(evidence/'script-defaults-console.log'),
            'TYE_TEST_STAGE2_EDITOR_POINTER_TRACE':str(evidence/'script-defaults-frames.log')})
    driver=None
    try:
        for attempt in range(2):
            driver=NativeDriver(args,evidence,'script-defaults-'+str(attempt));driver.deadline=time.monotonic()+150
            driver.click(driver.target('Content drawer',0))
            parts=Path(source_path).parts
            for depth in range(1,len(parts)):
                driver.click(driver.target('Directory:'+'/'.join(parts[:depth]),0))
            driver.click(driver.target('ProjectFile:'+source_path,0));driver.target('保存源资产')
            driver.click(driver.target('Content drawer',0))
            assert not any(row[5].startswith('World document:') for row in driver.rows()),'Source defaults opened a runtime World'
            if attempt==0:
                driver.click(source_author_row(driver,'选择实体 Ground'))
                for _ in range(32):
                    try:
                        button=source_author_row(driver,'添加 '+script_name);break
                    except RuntimeError as error:
                        if not str(error).startswith('Source author row not visible:'):raise
                        driver.click(source_author_row(driver,'下一页可添加组件'))
                else:raise RuntimeError('The source catalog did not expose the script default recipe')
                driver.click(button)
                assert source.read_bytes()==original,'Adding a script bypassed the source draft'
                driver.click(source_author_row(driver,'保存源资产'));driver.wait(lambda:count()==initial+1)
                driver.click(source_author_row(driver,'撤销'))
                driver.click(source_author_row(driver,'保存源资产'));driver.wait(lambda:count()==initial)
                driver.click(source_author_row(driver,'重做'))
                driver.click(source_author_row(driver,'保存源资产'));driver.wait(lambda:count()==initial+1)
            else:
                driver.target('保存源资产');assert count()==initial+1,'Added script did not survive a new process'
            quit_host(driver);driver.log.close();driver=None
        print('Native script defaults: source-only add, dirty draft, undo/redo, save, new-process reopen and exit=ok')
    except Exception as error:
        log=Path(driver.log.name).read_text(errors='replace')[-14000:] if driver else ''
        raise RuntimeError(f'{error}\nScript source Host:\n{log}') from error
    finally:
        if driver is not None:driver.close()


def check_source_resource_failure(project,host,evidence,prepare):
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/'Source/Assets/Scenes/Default.scene';world=project/'Source/Assets/Worlds/Default.world';metadata=project/'Source/Assets/Materials/DefaultCube.material.tyemeta'
    backup=evidence/'default-material.tyemeta';assert not backup.exists(),'Resource failure fixture requires its own metadata backup'
    original_source,original_world=source.read_bytes(),world.read_bytes();publication=evidence/'publication.log';driver=None
    args=SimpleNamespace(project=project,host=host,start_method=host.parent/'start_methods/tye_default_start_method.dylib',runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1','TYE_TEST_CONTENT_PUBLICATION_TRACE':str(publication)})
    def propose():
        row=driver.inspector_row('Intensity');driver.send(5,value=227,modifiers=1024);driver.click(row);driver.send(6,value=227)
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4);driver.send(7,text='2.5');driver.send(5,value=40);driver.send(6,value=40)
        driver.click(driver.target('应用到所有实例',2))
    try:
        driver=NativeDriver(args,evidence,'resource-failure');driver.deadline=time.monotonic()+100
        driver.click(hierarchy_author_row(driver,'Directional Light'));driver.click(driver.target('Light',2));driver.inspector_row('Intensity')
        before={name:hierarchy_author_row(driver,name)[2] for name in ('Skybox','Directional Light','Cube','Cube (1)')}
        metadata.rename(backup);propose()
        driver.wait(lambda:publication.exists() and 'code=project.asset_missing' in publication.read_text())
        assert source.read_bytes()==original_source and world.read_bytes()==original_world,'Resource preparation failure published content files'
        assert all(hierarchy_author_row(driver,name)[2]==identity for name,identity in before.items()),'Resource preparation failure replaced original native members'
        driver.wait(lambda:any(row[5]=='Intensity' and abs(float(row[6])-1.2)<.0001 for row in driver.rows()))
        backup.rename(metadata);propose()
        driver.wait(lambda:any(field['kind']=='float32' and abs(float(field['value'])-2.5)<.0001 for member in json.loads(source.read_text())['entities'] for record in member['records'] for field in record['fields']))
        driver.wait(lambda:'phase=4 saved=1' in publication.read_text())
        assert all(hierarchy_author_row(driver,name)[2]==identity for name,identity in before.items()),'Resource preparation retry recreated unrelated native members'
        quit_host(driver);driver.log.close();driver=None
        print('Source resource preparation: missing material identity refuses before file/native adoption; restored dependency reuses original owners and saves on retry=ok')
    finally:
        if driver is not None:driver.close()
        if backup.exists():backup.rename(metadata)
        source.write_bytes(original_source);world.write_bytes(original_world);prepare()


def check_association_actions(project,host,evidence,prepare):
    evidence.mkdir(parents=True,exist_ok=True)
    source=project/'Source/Assets/Scenes/Default.scene'
    world=project/'Source/Assets/Worlds/Default.world'
    original_source,original_world=source.read_bytes(),world.read_bytes()
    linked_path='Source/Assets/Scenes/Linked-'+evidence.name+'-'+uuid.uuid4().hex+'.scene';created=project/linked_path;created_meta=Path(str(created)+'.tyemeta')
    assert not created.exists() and not created_meta.exists(),'Association fixture requires its own exact new asset pair'
    args=SimpleNamespace(project=project,host=host,
        start_method=host.parent/'start_methods/tye_default_start_method.dylib',
        runtime_config=project/'.tye/runtime.json',use_project_archive=True,
        environment={'TYE_SILENT_STARTUP':'1','TYE_TEST_WINDOW_POINTER_PUMP':'1',
            'TYE_TEST_STAGE2_EDITOR_STOP_EPOCH':'2',
            'TYE_TEST_COMPONENT_FIELD_EDITS':str(evidence/'field-events.log'),
            'TYE_TEST_CONTENT_PUBLICATION_TRACE':str(evidence/'publication.log')})
    driver=None
    def contains_value(path,value):
        return any(field['value']==value for entity in json.loads(path.read_text())['entities']
            for record in entity['records'] for field in record['fields'])
    def select_light():
        driver.click(hierarchy_author_row(driver,'Directional Light'))
        driver.click(driver.target('Light',2))
        driver.inspector_row('Intensity')
    def propose(value):
        row=driver.inspector_row('Intensity')
        driver.send(5,value=227,modifiers=1024);driver.click(row);driver.send(6,value=227)
        driver.send(5,value=4,modifiers=1024);driver.send(6,value=4)
        driver.send(7,text=value);driver.send(5,value=40);driver.send(6,value=40)
        driver.target('应用到所有实例',2)
    try:
        driver=NativeDriver(args,evidence,'associations')
        driver.deadline=time.monotonic()+160
        select_light()
        propose('2.5');driver.click(driver.target('取消修改',2))
        driver.wait(lambda:not any(row[5]=='应用到所有实例' for row in driver.rows()))
        assert source.read_bytes()==original_source and world.read_bytes()==original_world,'Cancel changed the author content'
        propose('2.5');driver.click(driver.target('Cube',1))
        driver.wait(lambda:not any(row[5]=='应用到所有实例' for row in driver.rows()))
        assert source.read_bytes()==original_source and world.read_bytes()==original_world,'Changing selection applied a stale association intent'
        select_light()
        propose('2.5');driver.click(driver.target('应用到所有实例',2))
        driver.wait(lambda:contains_value(source,2.5))
        assert not json.loads(world.read_text())['instances'][0]['overrides'],'Apply promoted unrelated local values'
        driver.click(hierarchy_author_row(driver,'内容实例'))
        driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:not contains_value(source,2.5))
        driver.click(hierarchy_author_row(driver,'重做内容修改'))
        driver.wait(lambda:contains_value(source,2.5))
        source.write_bytes(original_source)
        driver.wait(lambda:any(row[5]=='Intensity' and abs(float(row[6])-1.2)<.00001 for row in driver.rows()))
        propose('2.5');driver.click(driver.target('应用到所有实例',2))
        driver.wait(lambda:contains_value(source,2.5))
        propose('3.5')
        driver.edit('新 Scene 路径',linked_path)
        driver.click(driver.target('另存新 Scene，仅替换当前实例',2))
        driver.wait(lambda:created.exists() and Path(str(created)+'.tyemeta').exists() and contains_value(created,3.5))
        identity=json.loads(Path(str(created)+'.tyemeta').read_text())['assetId']
        driver.wait(lambda:json.loads(world.read_text())['instances'][0]['asset']['asset']==identity)
        assert contains_value(source,2.5) and not contains_value(source,3.5),'Save As changed the old source'
        driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:json.loads(world.read_text())['instances'][0]['asset']['asset']!=identity)
        driver.wait(lambda:not created.exists() and not Path(str(created)+'.tyemeta').exists())
        driver.click(hierarchy_author_row(driver,'重做内容修改'))
        driver.wait(lambda:json.loads(world.read_text())['instances'][0]['asset']['asset']==identity)
        assert created.exists() and json.loads(Path(str(created)+'.tyemeta').read_text())['assetId']==identity,'Save-as redo did not restore the original asset identity and file pair'
        select_light()
        propose('4.5');driver.click(driver.target('解散关联并修改',2))
        driver.wait(lambda:not json.loads(world.read_text())['instances'] and contains_value(world,4.5))
        assert len(json.loads(world.read_text())['entities'])==4 and contains_value(created,3.5),'Dissolve lost the World environment or changed its source'
        driver.click(hierarchy_author_row(driver,'撤销内容修改'))
        driver.wait(lambda:len(json.loads(world.read_text())['instances'])==1 and len(json.loads(world.read_text())['entities'])==1)
        driver.click(hierarchy_author_row(driver,'重做内容修改'))
        driver.wait(lambda:not json.loads(world.read_text())['instances'] and contains_value(world,4.5))
        select_light()
        driver.edit('Intensity','5.5',numeric=True)
        driver.wait(lambda:contains_value(world,5.5))
        assert not any(row[5]=='应用到所有实例' for row in driver.rows()),'World-owned component still required a source association choice'
        quit_host(driver);driver.log.close();driver=None
        prepare()
        driver=NativeDriver(args,evidence,'dissolved-reopen')
        driver.deadline=time.monotonic()+45
        select_light()
        driver.wait(lambda:any(row[5]=='Intensity' and float(row[6])==5.5 for row in driver.rows()))
        quit_host(driver);driver.log.close();driver=None
        for attempt in range(3):
            source.write_bytes(original_source);world.write_bytes(original_world);prepare()
            driver=NativeDriver(args,evidence,'exemption-'+str(attempt))
            driver.deadline=time.monotonic()+45
            select_light();propose('3.5')
            driver.click(driver.target('豁免组件，仅修改当前实例',2))
            driver.wait(lambda:len(json.loads(world.read_text())['instances'][0]['overrides'])==1)
            assert json.loads(source.read_text())['exemptions'] and not contains_value(source,3.5),'Exemption promoted the local value into the source'
            if attempt==0:
                driver.deadline=time.monotonic()+75
                driver.click(hierarchy_author_row(driver,'内容实例'))
                driver.click(hierarchy_author_row(driver,'撤销内容修改'))
                driver.wait(lambda:not json.loads(source.read_text())['exemptions'] and not json.loads(world.read_text())['instances'][0]['overrides'])
                driver.click(hierarchy_author_row(driver,'重做内容修改'))
                driver.wait(lambda:json.loads(source.read_text())['exemptions'] and len(json.loads(world.read_text())['instances'][0]['overrides'])==1)
            quit_host(driver);driver.log.close();driver=None
        print('Native association input: cancel, source/apply/save-as/dissolve undo and redo, command rebinding, fresh-process World recovery and local exemption=ok')
    except Exception as error:
        if driver is not None:
            driver.log.flush();log=Path(driver.log.name).read_text(errors='replace')[-16000:]
            targets='\n'.join('|'.join(row) for row in driver.rows()[:60])
            fields=(evidence/'field-events.log').read_text(errors='replace')[-8000:] if (evidence/'field-events.log').exists() else ''
            publications=(evidence/'publication.log').read_text(errors='replace')[-12000:] if (evidence/'publication.log').exists() else ''
            raise RuntimeError(f'{error}\nNative association log:\n{log}\nField events:\n{fields}\nPublication:\n{publications}\nTargets:\n{targets}') from error
        raise
    finally:
        if driver is not None:
            if driver.process.poll() is None:
                driver.process.terminate()
                try:driver.process.wait(timeout=5)
                except subprocess.TimeoutExpired:driver.process.kill();driver.process.wait()
            driver.log.close()
        source.write_bytes(original_source);world.write_bytes(original_world)
        created.unlink(missing_ok=True);created_meta.unlink(missing_ok=True)
        prepare()
