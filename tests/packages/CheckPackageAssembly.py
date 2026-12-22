#!/usr/bin/env python3
"""Install built packages, discover their rules, then use the real native Host."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import wave


def main():
    parser=argparse.ArgumentParser()
    for arg in ('source-root','bundles','planner','probe','manager','ecs','compiler','world-probe','cmake'):
        parser.add_argument('--'+arg,required=True)
    args=parser.parse_args()
    sys.path.insert(0,str(Path(args.source_root)/'tools/project'))
    from project_discovery import run
    def call(command):
        result=subprocess.run(list(map(str,command)),capture_output=True,text=True,timeout=90)
        if result.returncode:
            raise RuntimeError(f'{command}\n{result.stdout}\n{result.stderr}')
        return result.stdout
    def write(path,value):
        path.parent.mkdir(parents=True,exist_ok=True)
        path.write_text(json.dumps(value,ensure_ascii=False),encoding='utf-8')
    with tempfile.TemporaryDirectory(prefix='tye-package-assembly-') as temporary:
        root=Path(temporary).resolve()/'项目 空间'
        root.mkdir()
        names=['AssemblyAuthoring','ComponentAuthoring','ScriptAuthoring','Fbx','Image','Wav','EcsScript','SceneDocument','Math','WorldAdapters','TransformEcs','RenderEcs','GameUi']
        installed=[]
        for name in names:
            target=root/'Source/Assets/Packages'/name
            shutil.copytree(Path(args.bundles)/name,target,ignore=shutil.ignore_patterns('__pycache__','*.pyc'))
            installed.append(dict(manifest=f'{name}/plugin.json'))
        (root/'Source').mkdir(exist_ok=True)
        write(root/'Source/Default.world',dict(schemaVersion=2,name='Main',validation='safe',
            install=['tye.ecs'],optionalCommands=[],entities=[],instances=[],
            commandPortDependencies=[dict(firstModule='tye.ecs.script',firstPort='tye.ecs.script.command.tick',
                secondModule='tye.ecs',secondPort='tye.ecs.command.structural_commit',activationModule='tye.ecs.script')]))
        with wave.open(str(root/'Source/tone.wav'),'wb') as output:
            output.setnchannels(1);output.setsampwidth(2);output.setframerate(48000)
            output.writeframes(struct.pack('<hh',8192,-8192))
        ecs=root/'Binaries'/Path(args.ecs).name
        ecs.parent.mkdir()
        shutil.copyfile(args.ecs,ecs)
        shutil.copyfile(args.ecs+'.manifest.json',str(ecs)+'.manifest.json')
        write(root/'.tye/Packages/installed.json',dict(schemaVersion=2,plugins=installed))
        write(root/'.tye/project.json',dict(schemaVersion=1,id='test.package.assembly',name='Package assembly',
            retainHistory=True,defaultLaunchProfile='.tye/Profiles/main.json'))
        profile=dict(schemaVersion=4,id='main',discovery='.tye/Build/discovery/active.json',
            resources=dict(assetRoot='Source',updates=dict(watch=False,pollMilliseconds=100,maxPendingMiB=64,maxPendingMiBPerSource=32,maxConcurrentPrepares=2,dirtyPolicy='reject'),dataCatalogs=[],importers=[],representations=[]),
            modules=[dict(manifest=ecs.relative_to(root).as_posix()+'.manifest.json',watch=False)],staticInstall=[],
            worlds=[dict(key='main',name='Main',content='Source/Default.world',validation='safe',install=['tye.ecs'],startActive=True,
                commandPortDependencies=[dict(firstModule='tye.ecs.script',firstPort='tye.ecs.script.command.tick',
                    secondModule='tye.ecs',secondPort='tye.ecs.command.structural_commit',activationModule='tye.ecs.script')])],
            enabledPlugins=[dict(id='tye.package.'+name,worlds=['main']) for name in ['fbx','image','wav','ecs_script','scene_document','math']])
        write(root/'.tye/Profiles/main.json',profile)
        plan=root/'.tye/Build/sources.json';output=root/'.tye/Build/discovery'
        stale=root/'.tye/Build/stale-sdk'
        write(stale/'RenderEcs/include/Support/tye/render_ecs/ComponentDefinitions.hpp','#error "Unselected SDK package must not shadow the installed package"\n')
        def discover():
            call([args.planner,'--project-root',root,'--output',plan])
            build=Path(args.planner).parent.parent
            include=[str(build/'module-sdk/include'),str(build/'owned-headers/public-Ecs'),str(build/'owned-headers/public-Transform'),str(build/'owned-headers/public-Render'),str(Path(args.source_root)/'modules/ordinary')]
            include.insert(0,str(stale))
            return run(plan,output,args.compiler,include,accept_schema=True)
        result=discover()
        assert {json.loads((root/m['manifest']).read_text())['id'] for m in result['assembly']['modules']}=={
            'tye.fbx.views','tye.image.view','tye.wav.view','tye.ecs.script','tye.scene_document'}
        assert len(result['assembly']['resources']['importers'])==4
        assert result['assembly']['resources']['representations'][0]['providerModuleId']=='tye.fbx.views'
        consumer=root/'.tye/Build/PackageConsumer.cpp'
        consumer.write_text('#include <Math/include/Support/tye/math/Math.hpp>\n#include <FBXClipView/include/Interface/tye/fbx/ClipView.h>\nint main(){return sizeof(TyeFbxClipTrackV1)==12?0:1;}\n')
        sdk=subprocess.run(['/usr/bin/xcrun','--sdk','macosx','--show-sdk-path'],capture_output=True,text=True,check=True).stdout.strip()
        call([args.compiler,'-std=c++20','-isysroot',sdk,'-I',str(Path(result['generation'])/'tye.adapter.assembly'),consumer,'-o',root/'.tye/Build/consumer'])
        call([root/'.tye/Build/consumer'])
        # Domain-only headers must compile without either ECS adapter package.
        build=Path(args.planner).parent.parent
        domain=root/'.tye/Build/RenderDomain.cpp'
        domain.write_text('#include <Render/include/Interface/tye/render/RenderScene.hpp>\n#include <Render/include/Interface/tye/render/RenderDispatchApi.hpp>\nint main(){return sizeof(tye::render::SourceHandle)==32?0:1;}\n')
        domain_command=[args.compiler,'-std=c++20','-isysroot',sdk,'-I',str(build/'module-sdk/include'),'-I',str(build/'owned-headers/public-Render'),'-I',str(build/'owned-headers/public-Ecs'),'-I',str(build/'owned-headers/public-Transform')]
        call(domain_command+[domain,'-o',root/'.tye/Build/domain'])
        for header in ('Render/include/Data/tye/render/MeshRenderer.hpp','Transform/include/Support/tye/transform/TransformDataBinding.hpp','RenderEcs/include/Data/tye/render_ecs/MeshRenderer.hpp','TransformEcs/include/Support/tye/transform_ecs/TransformDataBinding.hpp'):
            domain.write_text('#include <'+header+'>\n')
            refused=subprocess.run(domain_command+['-fsyntax-only',str(domain)],capture_output=True,text=True,timeout=30)
            assert refused.returncode and 'file not found' in refused.stderr,refused.stderr
        schema=root/'.tye/Schemas/Components.runtime.schema.lock.json'
        old_schema=schema.read_bytes() if schema.exists() else None
        profile['enabledPlugins'].append(dict(id='tye.package.world_adapters',worlds=['main']))
        profile['enabledPlugins'].append(dict(id='tye.package.render_ecs',worlds=['main']))
        profile['enabledPlugins'].append(dict(id='tye.package.game_ui',worlds=['main']))
        write(root/'.tye/Profiles/main.json',profile)
        adapters=discover()
        systems=root/'.tye/Build/Systems.cpp'
        systems.write_text('#include <ProjectComponentTraits.generated.hpp>\n#include <WorldAdapters/include/Support/tye/world_adapters/Systems.hpp>\n#include <RenderEcs/include/Support/tye/render_ecs/RenderPreparation.hpp>\nstatic_assert(tye::render::StaticMeshRendererLayout==0x2af24fd27763df61ull);\nstatic_assert(tye::render::SkinMeshRendererLayout==0x6ca5a0c2b54fb6a4ull);\nstatic_assert(sizeof(tye::render::StaticMeshRenderer)==32 && sizeof(tye::render::SkinMeshRenderer)==32);\ntemplate class tye::world_adapters::PhysicsSystem<>;\ntemplate class tye::world_adapters::AudioSystem<>;\n')
        build=Path(args.planner).parent.parent
        command=[args.compiler,'-std=c++20','-isysroot',sdk,'-I',str(Path(adapters['generation'])/'tye.adapter.assembly'),'-I',str(Path(adapters['generation'])/'tye.adapter.ecs.components'),'-I',str(build/'module-sdk/include'),'-I',str(build/'owned-headers/public-Ecs'),'-I',str(build/'owned-headers/public-Transform'),'-I',str(build/'owned-headers/public-Render'),'-I',str(Path(args.source_root)/'modules/ordinary')]
        command += ['-I',str(root/'Source/Assets/Packages/ComponentAuthoring/Source'),'-c',systems,'-o',root/'.tye/Build/systems.o']
        call(command)
        native=root/'.tye/Build/native';native.mkdir()
        catalog='''#include <ProjectComponents.generated.hpp>
#include <PackageComponents.generated.hpp>
#include "EcsComponentCatalog.hpp"
#include <array>
namespace tye::ecs { ComponentCatalog ProjectCatalog() noexcept {
static const auto types=[] {
std::vector<ComponentType> result;
const auto add=[&]<class T,class D>() {
auto type=[] {
if constexpr(requires{D::StableFieldsSnapshot;})return MakeComponentType<T,D>(D::Type,D::Layout,D::Version,ComponentSnapshotMode::StableFields);
else return MakeComponentType<T>(D::Type,D::Layout,D::Version);
}();type.StableName=D::StableName;type.DisplayName=D::Name;result.push_back(type);
};
std::apply([&]<class... Ts>(Ts...){(add.template operator()<Ts,generated_component_data::Definition<Ts>>(),...);},generated_component_data::Types{});
package_components::Visit(add);return result;}();
return types;} }
'''
        (native/'Catalog.cpp').write_text(catalog)
        registration=str(Path(adapters['generation'])/'tye.adapter.assembly')
        components=str(Path(adapters['generation'])/'tye.adapter.ecs.components')
        fixture=Path(args.source_root)/'tests/external/WorldAdapters/HostConsumer.cpp'
        cmake=f'''cmake_minimum_required(VERSION 3.22)
project(AdapterHostFixtures LANGUAGES CXX)
find_package(TyeProjectSdk CONFIG REQUIRED)
set(HEADERS "{registration}" "{components}" "{root}/Source/Assets/Packages/ComponentAuthoring/Source")
function(provider target entry)
 add_library(${{target}} SHARED "${{entry}}" ${{ARGN}})
 add_executable(${{target}}_author "${{TYE_PROJECT_SDK_AUTHOR_SOURCE}}" ${{ARGN}})
 foreach(t ${{target}} ${{target}}_author)
  target_compile_features(${{t}} PRIVATE cxx_std_20)
  target_link_libraries(${{t}} PRIVATE TYE::ModuleSdk)
  target_include_directories(${{t}} PRIVATE ${{TYE_PROJECT_SDK_INCLUDE_ROOTS}} ${{HEADERS}} "${{TYE_PROJECT_SDK_ECS_ADAPTER_ROOT}}")
  target_compile_definitions(${{t}} PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
 endforeach()
 target_compile_definitions(${{target}}_author PRIVATE TYE_MANIFEST_GENERATION_POLICY=0 TYE_MANIFEST_MODULE_SOURCE="${{entry}}")
 set_target_properties(${{target}} PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
 target_link_options(${{target}} PRIVATE "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
 add_dependencies(${{target}} ${{target}}_author)
 add_custom_command(TARGET ${{target}} POST_BUILD COMMAND $<TARGET_FILE:${{target}}_author> $<TARGET_FILE:${{target}}> "$<TARGET_FILE:${{target}}>.manifest.json")
endfunction()
provider(tye_ecs "${{TYE_PROJECT_SDK_ECS_ENTRY}}" "${{CMAKE_CURRENT_SOURCE_DIR}}/Catalog.cpp")
foreach(t tye_ecs tye_ecs_author)
 target_link_libraries(${{t}} PRIVATE TYE::EcsRuntime)
 target_include_directories(${{t}} SYSTEM PRIVATE "${{TYE_PROJECT_SDK_ENTT_ROOT}}")
endforeach()
provider(tye_adapter_consumer "{fixture}")
'''
        (native/'CMakeLists.txt').write_text(cmake)
        call([args.cmake,'-S',native,'-B',native/'build',f'-DTyeProjectSdk_DIR={build}/project-sdk',f'-DCMAKE_CXX_COMPILER={args.compiler}',f'-DCMAKE_OSX_SYSROOT={sdk}'])
        call([args.cmake,'--build',native/'build','-j','2'])
        print(call([args.world_probe,native/'build/tye_ecs.dylib.manifest.json',build/'bin/tye_transform.dylib.manifest.json',build/'bin/tye_physics.dylib.manifest.json',build/'bin/tye_audio.dylib.manifest.json',native/'build/tye_adapter_consumer.dylib.manifest.json',build/'bin/tye_transform_ecs.dylib.manifest.json',native]),end='')
        del profile['enabledPlugins'][-3:]
        if old_schema is None:schema.unlink(missing_ok=True)
        else:schema.write_bytes(old_schema)
        write(root/'.tye/Profiles/main.json',profile)
        discover()
        print(call([args.probe,root,args.manager]),end='')
        discover()
        call([args.probe,root,args.manager,'--save'])
        call([args.probe,root,args.manager,'project.discovery_invalid'])
        discover()
        call([args.probe,root,args.manager,'--disabled'])
        write(root/'.tye/Profiles/main.json',profile)
        discover()
        declaration=root/'Source/Assets/Packages/Fbx/Source/Registration.hpp'
        active=root/profile['discovery']
        snapshot=active.read_bytes()
        displaced=json.loads(snapshot)
        displaced['projectRoot']=str(root.parent/'previous-folder')
        write(active,displaced)
        assert 'Rebuild the project in this folder' in call([args.probe,root,args.manager,'project.discovery_invalid'])
        active.write_bytes(snapshot)
        original=declaration.read_text()
        declaration.write_text(original+'\n// changed after discovery\n')
        assert declaration.name in call([args.probe,root,args.manager,'project.discovery_invalid'])
        declaration.write_text(original)
        # Inventory changes also reject, even if all previously checked files match.
        added=root/'Source/Added.hpp';added.write_text('#pragma once\n')
        call([args.probe,root,args.manager,'project.discovery_invalid'])
        added.unlink()
        print(call([args.probe,root,args.manager]),end='')
        registration=root/'Source/Assets/Packages/Wav/Source/Registration.generated.json'
        value=json.loads(registration.read_text());value['resources']['importers'][0]['buildId']='wrong-build'
        write(registration,value);discover()
        failed=subprocess.run([args.probe,str(root),args.manager],capture_output=True,text=True,timeout=90)
        assert failed.returncode and 'build' in failed.stderr.lower(),failed.stderr
    print('Package assembly: real ABI-derived registration, selected dependency closure, stale input/inventory refusal, Host build-id validation and cleanup=ok')


if __name__=='__main__':
    main()
