"""Exercise the real Hub creator, initial open, first build and strict rebuild."""
import argparse
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import sys
import uuid
from contextlib import contextmanager

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'external/Stage2Editor'))
from CheckContentAuthoring import check_source_editor,check_association_actions,check_shared_source_publication,check_instance_actions,check_content_reload,check_rejected_content_graph,check_world_save_retry,check_world_member_creation,check_source_exit_prompt,check_distinct_scene_instances,check_producer_source_validation
from CheckContentAuthoring import check_playback_isolation,check_material_author,check_material_identity_relocation,check_shader_author,check_render_asset_creation,check_asset_index_navigation,check_source_resource_failure,check_primitive_material_assignment,check_asset_relocation,check_material_world_budget
from CheckContentAuthoring import check_data_asset_authoring,check_project_settings_authoring,check_material_texture_authoring
from CheckContentAuthoring import check_nested_prefab_preview,check_prefab_primary_authoring,check_project_playback
from CheckContentAuthoring import check_world_scene_export


def install_world_host_fixture(args, project):
    for package in ('ScriptAuthoring', 'EcsScript'):
        call([args.bins/'tye_project_packages', '--project-root', project, '--install',
              args.bins.parent/'package-bundles'/package])
    assets = project/'Source/Assets'
    scripts = assets/'Scripts'
    scripts.mkdir(exist_ok=True)
    shutil.copy2(args.source_root/'tests/fixtures/WorldHostRuntimeScript.hpp', scripts/'RuntimeHostProbe.hpp')
    shutil.copy2(args.source_root/'tests/fixtures/WorldHostEditorScripts.hpp', assets/'Editor/EditorScripts.hpp')
    world = assets/'Worlds/Default.world'
    value = json.loads(world.read_text())
    value['install'].insert(value['install'].index('tye.project.default_world'), 'tye.ecs.script')
    value['commandPortDependencies'].append(dict(
        firstModule='tye.ecs.script', firstPort='tye.ecs.script.command.tick',
        secondModule='tye.project.default_world', secondPort='tye.project.default_world.seed',
        activationModule='tye.project.default_world'))
    world.write_text(json.dumps(value, ensure_ascii=False, indent=2)+'\n')
    call([args.bins/'tye_project_packages', '--project-root', project, '--enable', 'tye.package.ecs_script'])


def author_world_host_fixture(project, pointer):
    generated = json.loads(pointer.read_text())
    scripts = (project/generated['generation']).resolve()
    catalog = next(scripts.rglob('ProjectScripts.generated.hpp')).read_text()
    schema = int(re.search(r'Hash=(\d+)ull;', catalog)[1])
    type_id = int(re.search(r'Type=(\d+)ull;', catalog)[1])
    fields = {name:int(field_id) for field_id, name in re.findall(
        r'\{(\d+)ull,TYE_SCRIPT_\w+,\d+,"(\w+)"', catalog)}
    root, child = f'{1:032x}', f'{2:032x}'
    prefab = project/'Source/Assets/Prefabs/WorldHost.prefab'
    prefab.parent.mkdir(exist_ok=True)
    asset = uuid.uuid4().hex
    prefab.write_text(json.dumps(dict(schemaVersion=1, kind='prefab', primary=root, exemptions=[], entities=[
        dict(id=root, name='Script owner', parent='0'*32, records=[
            dict(type=f'{type_id:016x}',schema=f'{schema:016x}',version=1,enabled=True,kind='script',fields=[
                dict(id=f"{fields['Target']:016x}",kind='entity',value=child),
                dict(id=f"{fields['Count']:016x}",kind='uint32',value=0)])]),
        dict(id=child,name='Script target',parent=root,records=[])]),indent=2)+'\n')
    Path(str(prefab)+'.tyemeta').write_text(json.dumps(dict(schemaVersion=1,assetId=asset))+'\n')
    world = project/'Source/Assets/Worlds/Default.world'
    value = json.loads(world.read_text())
    value['instances'].extend(dict(id=uuid.uuid4().hex, asset=dict(asset=asset,subresource=''), overrides=[]) for _ in range(2))
    world.write_text(json.dumps(value,ensure_ascii=False,indent=2)+'\n')

@contextmanager
def project_fixture():
    directory=Path(tempfile.mkdtemp(prefix='tye-new-package-project-')).resolve()
    try:yield directory
    except BaseException:
        print('Content project failure evidence retained at '+str(directory),flush=True)
        raise
    else:shutil.rmtree(directory)


def call(command,ok=True,env=None):
    result=subprocess.run(list(map(str,command)),capture_output=True,text=True,timeout=180,env=env)
    if (result.returncode==0)!=ok:raise RuntimeError(f'{command}\n{result.stdout}\n{result.stderr}')
    return result


def main():
    parser=argparse.ArgumentParser()
    for name in ('source-root','probe','bins','sdk','host','cmake','compiler'):parser.add_argument('--'+name,required=True,type=Path)
    parser.add_argument('--asset-authoring-only',action='store_true')
    parser.add_argument('--source-publication-only',action='store_true')
    parser.add_argument('--data-authoring-only',action='store_true')
    parser.add_argument('--foundation-authoring-only',action='store_true')
    parser.add_argument('--import-authoring-only',action='store_true')
    parser.add_argument('--prefab-authoring-only',action='store_true')
    parser.add_argument('--world-host-authoring-only',action='store_true')
    args=parser.parse_args()
    with project_fixture() as directory:
        workspace=Path(directory).resolve();hub=workspace/'tyehub'
        (hub/'.tye/Build').mkdir(parents=True)
        (hub/'.tye/project.json').write_text(json.dumps(dict(id='test.hub',name='Hub')))
        shutil.copytree(args.source_root/'templates/EmptyProject',workspace/'templates/EmptyProject')
        staged=hub/'.tye/Build/Modules';staged.mkdir()
        names=['tye_window_sdl3','tye_editor','tye_project_workspace','tye_project_workspace_editor','tye_project_default_world','tye_ecs','tye_transform','tye_render','tye_ui']
        for name in names:
            source=args.bins/('default-project' if name in ('tye_project_default_world','tye_ecs') else '')/(name+'.dylib')
            for path in (source,Path(str(source)+'.manifest.json')):shutil.copy2(path,staged/path.name)
        manager=args.bins/'project_manager/tye_default_project_manager.dylib'
        for path in (manager,Path(str(manager)+'.manifest.json')):shutil.copy2(path,staged/path.name)
        for name in ('AssemblyAuthoring','ComponentAuthoring','TransformEcs','RenderEcs','GameUi','SceneDocument','SceneContent','EditorWindows'):
            shutil.copytree(args.bins.parent/'package-bundles'/name,hub/'.tye/Build/PackageBundles'/name)
        call([args.probe,'--create-empty',hub,'Package Project'])
        project=workspace/'Package Project';profile=project/'.tye/Profiles/Editor.json'
        intent=project/'.tye/Settings/InitialDiscovery.json'
        assert intent.is_file() and 'discovery' not in json.loads(profile.read_text())
        assert json.loads((project/'.tye/Packages/installed.json').read_text())['schemaVersion']==2
        call([args.host,'--runtime-config',project/'.tye/runtime.json','--epochs','3'])
        if args.import_authoring_only:
            call([args.bins/'tye_project_packages','--project-root',project,'--install',args.bins.parent/'package-bundles/Image','--enable','tye.package.image'])
        if args.world_host_authoring_only:
            install_world_host_fixture(args, project)
        build=project/'.tye/Build/Project'
        command=[args.cmake,'-S',project/'Source/Engine/Build','-B',build,
            '-DTyeProjectSdk_DIR='+str(args.sdk),'-DCMAKE_CXX_COMPILER='+str(args.compiler)]
        call(command)
        assert not intent.exists(),'Initial schema intent must be consumed after successful configuration'
        pointer=project/json.loads(profile.read_text())['discovery']
        assert pointer.is_file() and (project/'.tye/Schemas/Components.runtime.schema.lock.json').is_file()
        if args.world_host_authoring_only:
            author_world_host_fixture(project, pointer)
            call(command)
        call([args.cmake,'--build',build,'-j','2'])
        call([args.host,'--runtime-config',project/'.tye/runtime.json','--epochs','3'])
        if args.world_host_authoring_only:
            check_world_scene_export(project, args.host, workspace/'world-scene-evidence', lambda: call(command))
            check_project_playback(project, args.host, workspace/'world-host-evidence',
                                   lambda: call(command), script_isolation=True)
            print('World authoring: full Scene export/reopen, isolated scripts and two Prefab reference domains=ok')
            return
        scene=project/'Source/Assets/Scenes/Default.scene'
        scene.write_text(json.dumps(json.loads(scene.read_text()),ensure_ascii=False,indent=4)+'\n',encoding='utf-8')
        call(command)
        if args.prefab_authoring_only:
            check_prefab_primary_authoring(project,args.host,workspace/'prefab-primary-evidence',lambda:call(command))
            check_nested_prefab_preview(project,args.host,workspace/'prefab-nested-evidence',lambda:call(command),True,True,True)
            check_project_playback(project,args.host,workspace/'playback-evidence',lambda:call(command))
            print('New package Prefabs: actual template creation/first open/independent build, primary/explicit members, two-level repeated composition, origin source/history, dissolve/overrides, fixed commands, cold World/Game and playback retirement=ok')
            return
        if args.import_authoring_only:
            check_material_texture_authoring(project,args.host,workspace/'import-settings-evidence',lambda:call(command),True)
            print('New package imports: actual template creation/build, PNG metadata identity/options, original GPU adoption/refusal/retry, playback isolation and cold World/Game=ok')
            return
        if args.data_authoring_only or args.foundation_authoring_only:
            if args.foundation_authoring_only:check_project_settings_authoring(project,args.host,workspace/'settings-evidence',lambda:call(command))
            check_data_asset_authoring(project,args.host,workspace/'data-asset-evidence',lambda:call(command))
            print('New package authoring: actual template creation, first open, independent build, settings/data authoring/reopen, playback refusal and retirement=ok')
            return
        if not args.asset_authoring_only and not args.source_publication_only:
            check_source_editor(project,args.host,workspace/'source-author-evidence')
            check_producer_source_validation(project,args.host,workspace/'producer-validation-evidence')
            check_source_exit_prompt(project,args.host,workspace/'source-exit-evidence',lambda:call(command))
        if not args.source_publication_only:
            check_asset_relocation(project,args.host,workspace/'asset-relocation-evidence',lambda:call(command))
            check_primitive_material_assignment(project,args.host,workspace/'material-assignment-evidence',lambda:call(command))
            check_material_world_budget(project,args.host,workspace/'material-budget-evidence',lambda:call(command))
            check_render_asset_creation(project,args.host,workspace/'render-asset-create-evidence')
            check_asset_index_navigation(project,args.host,workspace/'asset-index-evidence',lambda:call(command))
            check_material_author(project,args.host,workspace/'material-author-evidence')
            check_shader_author(project,args.host,workspace/'shader-author-evidence')
            check_material_identity_relocation(project,args.host,workspace/'material-identity-evidence',lambda:call(command))
        if args.asset_authoring_only:
            print('New package assets: actual project creation/build, Static Material/Shader drafts, paired identities, save/reopen, live resource updates and clean exit=ok')
            return
        call(command)
        settings=json.loads(profile.read_text())
        settings['worlds'][0]['startActive']=True
        profile.write_text(json.dumps(settings,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
        call(command)
        call([args.cmake,'--build',build,'-j','2'])
        trace=workspace/'loaded-scene.txt'
        environment=dict(os.environ,TYE_SILENT_STARTUP='1',TYE_TEST_DEFAULT_WORLD_TRACE=str(trace))
        first_run=call([args.host,'--runtime-config',project/'.tye/runtime.json','--epochs','3'],env=environment)
        assert trace.is_file() and 'entities=4 sky=1 lights=1 cubes=2' in trace.read_text(), 'Authored Scene did not materialize through the real World graph'
        if args.source_publication_only:
            check_source_resource_failure(project,args.host,workspace/'resource-failure-evidence',lambda:call(command))
            check_association_actions(project,args.host,workspace/'association-evidence',lambda:call(command))
            check_shared_source_publication(project,args.host,workspace/'shared-source-evidence',lambda:call(command))
            print('New package source publication: actual project, original resource/Render/owner candidates, associated edits, two Worlds, failure preservation and clean exit=ok')
            return
        check_playback_isolation(project,args.host,workspace/'playback-evidence')
        check_association_actions(project,args.host,workspace/'association-evidence',lambda:call(command))
        check_instance_actions(project,args.host,workspace/'instance-evidence',lambda:call(command))
        check_distinct_scene_instances(project,args.host,workspace/'distinct-scenes-evidence',lambda:call(command))
        check_world_member_creation(project,args.host,workspace/'world-member-evidence',lambda:call(command))
        check_shared_source_publication(project,args.host,workspace/'shared-source-evidence',lambda:call(command))
        check_world_save_retry(project,args.host,workspace/'world-save-retry-evidence',lambda:call(command),close_pending=True)
        check_content_reload(project,args.host,workspace/'content-reload-evidence',lambda:call(command))
        check_rejected_content_graph(project,args.host,workspace/'rejected-graph-evidence',lambda:call(command))
        def commands(result):
            match=re.search(r'commands=(\d+)',result.stdout+result.stderr)
            assert match,'Host did not report its actual command count'
            return int(match.group(1))
        world_path=project/'Source/Assets/Worlds/Default.world'
        world=json.loads(world_path.read_text())
        repeated=json.loads(json.dumps(world['instances'][0]))
        repeated['id']='13b158e425eb46ae91017ea630386201'
        world['instances'].append(repeated)
        world_path.write_text(json.dumps(world,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
        call(command)
        second_run=call([args.host,'--runtime-config',project/'.tye/runtime.json','--epochs','3'],env=environment)
        assert 'entities=7 sky=1 lights=2 cubes=4' in trace.read_text(),'Repeated Scene did not create independent members alongside the World environment'
        assert commands(first_run)==commands(second_run),'Scene instance count changed the World command count'
        world['instances']=[]
        world_path.write_text(json.dumps(world,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
        call(command)
        empty_run=call([args.host,'--runtime-config',project/'.tye/runtime.json','--epochs','3'],env=environment)
        assert 'entities=1 sky=1 lights=0 cubes=0' in trace.read_text(),'World without a Scene did not preserve its own environment'
        assert commands(first_run)==commands(empty_run),'Removing all Scene instances changed the World command count'
        # A World may consist only of a domain service. Its author document,
        # not global profile availability, selects ECS/content consumers.
        service_profile_bytes=profile.read_bytes();service_path=world_path.parent/'ServiceOnly.world'
        service_meta=Path(str(service_path)+'.tyemeta')
        assert not service_path.exists() and not service_meta.exists()
        try:
            no_ecs=json.loads(json.dumps(world));no_ecs['install']=['tye.transform'];no_ecs['entities']=[]
            no_ecs['optionalCommands']=[];no_ecs['commandPortDependencies']=[]
            service_profile=json.loads(service_profile_bytes)
            service_profile['worlds'][0]['startActive']=False
            service_profile['worlds'].append(dict(key='service',content=service_path.relative_to(project).as_posix(),startActive=True))
            profile.write_text(json.dumps(service_profile,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
            service_path.write_text(json.dumps(no_ecs,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
            service_meta.write_text(json.dumps(dict(schemaVersion=1,assetId=uuid.uuid4().hex))+'\n',encoding='utf-8');call(command)
            trace.unlink(missing_ok=True)
            no_ecs_run=call([args.host,'--runtime-config',project/'.tye/runtime.json','--epochs','3'],env=environment)
            assert not trace.exists() and commands(no_ecs_run)<commands(empty_run),'A pure service World installed ECS/content commands from the profile'
        finally:
            profile.write_bytes(service_profile_bytes);service_path.unlink(missing_ok=True);service_meta.unlink(missing_ok=True);call(command)
        previous=pointer.read_bytes()
        (project/'Source/Assets/Extra.hpp').write_text('''#pragma once
#include "ComponentDeclaration.hpp"
namespace validation {struct Extra {float Value=1;};}
TYE_ECS_COMPONENT(validation::Extra,"validation.extra",1)
''')
        refused=call(command,False)
        assert 'not locked' in refused.stderr and pointer.read_bytes()==previous
        assert not intent.exists(),'Ordinary builds must not regain initial schema acceptance'
        print('New package project: native creation, first build, authored Scene, repeated instances with fixed commands, empty World, service World without ECS, strict rebuild and Host exit=ok')


if __name__=='__main__':main()
