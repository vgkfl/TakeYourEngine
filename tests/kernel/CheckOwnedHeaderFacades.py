"""Check exact leaf facades against the canonical ownership inventory."""
import argparse
import hashlib
import json
from pathlib import Path


def verify(root, rows, repository):
    expected = {row['include']: repository / row['canonical'] for row in rows}
    actual = {}
    for path in root.rglob('*'):
        if path.is_dir():
            if path.is_symlink():
                raise ValueError(f'whole-directory header alias: {path}')
            continue
        actual[path.relative_to(root).as_posix()] = path
    if set(actual) != set(expected):
        raise ValueError(f'facade inventory mismatch {root}: missing={set(expected)-set(actual)}, extra={set(actual)-set(expected)}')
    for logical, path in actual.items():
        canonical = expected[logical]
        if path.is_symlink() and path.resolve(strict=True) != canonical.resolve(strict=True):
            raise ValueError(f'noncanonical facade leaf: {path}')
        if hashlib.sha256(path.read_bytes()).digest() != hashlib.sha256(canonical.read_bytes()).digest():
            raise ValueError(f'stale facade leaf: {path}')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source-root', required=True, type=Path)
    parser.add_argument('--build-root', required=True, type=Path)
    args = parser.parse_args()
    repo, build = args.source_root.resolve(), args.build_root.resolve()
    rows = json.loads((repo / 'cmake/modules/OwnedHeaderMap.json').read_text())
    public = [r for r in rows if r['category'] != 'coreOnly' and not r['include'].endswith('/ModuleBinaryApi.hpp')]
    sdk_owners = {'ModuleSdk', 'ModuleManager', 'Scheduler', 'WorldManager', 'ResourceManager'}
    verify(build / 'module-sdk/include', [r for r in public if r['owner'] in sdk_owners], repo)
    verify(build / 'project-manager-contract/include', [r for r in public if r['owner'] == 'ProjectManager'], repo)
    default_editor = {'Editor/include/Interface/tye/editor/' + name + '.hpp' for name in
                      ('EditorDirectoryPanelApi', 'EditorProjectBuildPanelApi', 'EditorConsolePanelApi', 'EditorSimulationApi', 'EditorPlaybackHostApi')}
    verify(build / 'default-start-editor-contract/include',
           [r for r in public if r['include'] in default_editor], repo)
    default_content={
        'SceneContent/include/Interface/tye/scene_content/'+name+'.hpp' for name in ('ContentPublishApi','SceneContentControlApi','ContentValidationApi','ContentResourcePrepareApi')}
    default_content.update('SceneContent/include/Support/tye/scene_content/'+name+'.hpp' for name in ('ContentFiles','ContentSource','WorldContent'))
    default_content.update('SceneDocument/include/Support/tye/scene_document/'+name+'.hpp' for name in ('ContentJson','ContentDocument','ContentOverrides','PrefabComposition'))
    default_content.add('SceneDocument/include/Interface/tye/scene_document/SceneDocumentControlApi.hpp')
    default_content.update('Ecs/include/Interface/tye/ecs/'+name for name in ('EcsControlApi.hpp','EcsWorldApi.h','EcsEntityRefApi.h','EcsAuthoringApi.h'))
    default_content.update('Transform/include/Interface/tye/transform/'+name for name in ('TransformControlApi.hpp','TransformApi.h','TransformAuthoringApi.h'))
    default_content.update('EcsScript/include/Interface/tye/ecs_script/'+name for name in ('EcsScriptControlApi.hpp','EcsScriptApi.h','EcsScriptAuthoringApi.h'))
    verify(build/'default-start-content-contract/include',[r for r in public if r['include'] in default_content],repo)
    for owner in ('Math', 'FakeFBX', 'Foundation', 'Ecs', 'Gameplay', 'AppKitLauncher', 'resources'):
        verify(build / 'owned-headers' / ('public-' + owner), [r for r in public if r['owner'] == owner], repo)
    for owner in ('common', 'Executor', 'Scheduler', 'ModuleManager', 'WorldManager', 'ResourceManager', 'RuntimeControl', 'Bootstrapper'):
        private = [r for r in rows if r['owner'] == owner and r['category'] == 'coreOnly']
        if owner == 'Executor':
            verify(build / 'owned-headers/ExecutionContracts', [r for r in private if '/tye/execution/' in r['include']], repo)
            private = [r for r in private if '/tye/executor/' in r['include']]
        verify(build / 'owned-headers' / owner, private, repo)
    print('Exact owner facades match canonical inventory; execution/executor remain separate')


if __name__ == '__main__':
    main()
