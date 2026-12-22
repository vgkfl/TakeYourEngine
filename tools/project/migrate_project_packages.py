"""Explicit, recoverable migration of the old Plugins installation layout."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import shutil
import uuid
import re
from contextlib import ExitStack
from stage_local_transaction import digest,stage_files,write_journal

PACKAGES='Source/Assets/Packages'
CATALOG='.tye/Packages/installed.json'


def approved(root,path,existing=True):
    candidate=Path(path)
    if not candidate.is_absolute():candidate=root/candidate
    if candidate.is_symlink() or any(p.is_symlink() for p in candidate.parents):raise ValueError('Package migration paths cannot contain symlinks')
    resolved=candidate.resolve(strict=existing)
    if not resolved.is_relative_to(root):raise ValueError('Package migration path escaped its project')
    return resolved


def tree(root,path,ignore_pending=False):
    path=approved(root,path)
    if not path.is_dir():raise ValueError('Package owner is not a directory')
    result={}
    for item in sorted(path.rglob('*')):
        approved(root,item)
        if ignore_pending and item==path/'.tye-install-pending':continue
        if item.is_dir():continue
        if not item.is_file():raise ValueError('Unsupported package input')
        result[item.relative_to(path).as_posix()]=digest(item)
    return result


def locked(held,root,path,nonblocking=False):
    path=approved(root,path,False)
    token=held.enter_context(os.fdopen(os.open(path,os.O_RDWR|os.O_CREAT|os.O_NOFOLLOW,0o600),'a+b'))
    fcntl.flock(token,fcntl.LOCK_EX|(fcntl.LOCK_NB if nonblocking else 0))


def validate_state(root,state):
    if state.get('schemaVersion')!=1 or state.get('phase') not in ('preparing','committed') or not isinstance(state.get('entries'),list):raise ValueError('Invalid package migration journal')
    if not re.fullmatch('[0-9a-f]{64}',state.get('legacyHash','')):raise ValueError('Invalid migration catalog hash')
    expected=[];old_owners=[];identities=set()
    for entry in state['entries']:
        identity=entry.get('id','')
        if not re.fullmatch('[A-Za-z0-9][A-Za-z0-9_.-]{0,127}',identity) or identity in identities:raise ValueError('Invalid migration package identity')
        identities.add(identity)
        source=approved(root,entry['old'],False);destination=approved(root,entry['new'],False)
        if not source.is_relative_to(root/'Plugins') or source==root/'Plugins' or destination.parent!=root/PACKAGES or not re.fullmatch(re.escape(identity)+'-migrated-[0-9a-f]{12}',destination.name):raise ValueError('Migration owner does not match the approved layout')
        if any(source==p or source in p.parents or p in source.parents for p in old_owners):raise ValueError('Migration owners overlap')
        old_owners.append(source)
        snapshot=entry.get('files')
        if not isinstance(snapshot,dict) or 'plugin.json' not in snapshot:raise ValueError('Migration owner lacks its original content snapshot')
        for name,value in snapshot.items():
            logical=Path(name)
            if logical.is_absolute() or '..' in logical.parts or not re.fullmatch('[0-9a-f]{64}',value):raise ValueError('Invalid migration file snapshot')
        expected.append(dict(manifest=destination.name+'/plugin.json'))
    if state.get('catalog')!=dict(schemaVersion=2,plugins=expected):raise ValueError('Migration catalog differs from its owned destinations')


def migrate(root):
    root=Path(root).resolve(strict=True)
    legacy=approved(root,root/'Plugins/installed.json',False);target=approved(root,root/CATALOG,False)
    directory=approved(root,root/'.tye/Cache/Packages',False);directory.mkdir(parents=True,exist_ok=True)
    journal=directory/'layout-migration.json'
    with ExitStack() as held:
        locked(held,root,directory/'.tye-install.lock')
        if (root/'Plugins').exists():
            locked(held,root,root/'Plugins/.tye-install.lock')
        approved(root,journal,False)
        if journal.exists():state=json.loads(journal.read_text())
        else:
            if not legacy.exists():return False
            if target.exists():raise ValueError('Both layouts exist; resolve the catalog conflict before migration')
            old=json.loads(approved(root,legacy).read_text())
            if old.get('schemaVersion')!=1 or not isinstance(old.get('plugins'),list):raise ValueError('Invalid legacy package catalog')
            entries=[];new=[];seen=set()
            for record in old['plugins']:
                logical=Path(record['manifest'])
                if logical.is_absolute() or '..' in logical.parts:raise ValueError('Invalid old package manifest path')
                manifest=approved(root,root/'Plugins'/logical)
                if manifest.name!='plugin.json' or not manifest.is_relative_to(root/'Plugins'):raise ValueError('Legacy catalog does not reference an owned plugin.json')
                descriptor=json.loads(manifest.read_text());identity=descriptor.get('id','')
                if not isinstance(identity,str) or not re.fullmatch('[A-Za-z0-9][A-Za-z0-9_.-]{0,127}',identity) or identity in seen:raise ValueError('Invalid old package identity')
                seen.add(identity)
                old_directory=manifest.parent
                if old_directory==root/'Plugins' or any(old_directory==Path(e['old']) or old_directory in Path(e['old']).parents or Path(e['old']) in old_directory.parents for e in entries):raise ValueError('Legacy package owners overlap')
                leaf=identity+'-migrated-'+uuid.uuid4().hex[:12]
                destination=root/PACKAGES/leaf
                if destination.exists():raise ValueError('Migration destination already exists')
                entries.append(dict(id=identity,old=str(old_directory),new=str(destination),files=tree(root,old_directory)))
                new.append(dict(manifest=leaf+'/plugin.json'))
            state=dict(schemaVersion=1,legacyHash=digest(legacy),entries=entries,catalog=dict(schemaVersion=2,plugins=new),phase='preparing')
            write_journal(journal,state)
        validate_state(root,state)
        for entry in state['entries']:
            for path in [root/'Plugins'/('.tye-use-'+entry['id']+'.lock'),directory/('.tye-use-'+entry['id']+'.lock')]:
                path=approved(root,path,False);path.parent.mkdir(parents=True,exist_ok=True)
                try:locked(held,root,path,True)
                except BlockingIOError:raise ValueError('Close sessions using package '+entry['id']+' before migration')
        if not target.exists():
            if not legacy.exists() or digest(legacy)!=state['legacyHash']:raise ValueError('Legacy package catalog changed during migration')
            for entry in state['entries']:
                source=approved(root,entry['old']);destination=approved(root,entry['new'],False)
                if tree(root,source)!=entry['files']:raise ValueError('Legacy package content changed during migration')
                if not destination.exists():
                    for item in source.rglob('*'):
                        if item.is_symlink() or not(item.is_dir() or item.is_file()):raise ValueError('Unsupported package input')
                    destination.parent.mkdir(parents=True,exist_ok=True)
                    scratch=destination.with_name('.'+destination.name+'.preparing')
                    if scratch.exists():shutil.rmtree(scratch)
                    shutil.copytree(source,scratch)
                    (scratch/'.tye-install-pending').touch()
                    os.replace(scratch,destination)
                if tree(root,destination,True)!=entry['files'] or tree(root,source)!=entry['files']:raise ValueError('Migration copy differs from its original content')
            candidate=approved(root,directory/'layout-catalog.prepared.json',False)
            candidate.write_text(json.dumps(state['catalog'],ensure_ascii=False,indent=2)+'\n')
            expected={legacy:state['legacyHash']}
            for entry in state['entries']:
                expected.update({Path(entry['old'])/name:value for name,value in entry['files'].items()})
            stage_files([(candidate,target)],root,replace=False,expected_digests=expected)
            candidate.unlink(missing_ok=True)
        if json.loads(approved(root,target).read_text())!=state['catalog']:raise ValueError('Canonical package catalog conflicts with the pending migration')
        state['phase']='committed';write_journal(journal,state)
        backup=approved(root,root/'.tye/Backups/Packages/layout-migration',False);backup.mkdir(parents=True,exist_ok=True)
        for entry in state['entries']:
            source=approved(root,entry['old'],False);destination=approved(root,entry['new'])
            if tree(root,destination,True)!=entry['files']:raise ValueError('Published migration content changed')
            (destination/'.tye-install-pending').unlink(missing_ok=True)
            archive=backup/destination.name
            if source.exists():
                if tree(root,source)!=entry['files']:raise ValueError('Legacy package changed before recovery archival')
                if archive.exists():raise ValueError('Legacy backup conflicts with a pending owner')
                os.replace(source,archive)
        if legacy.exists():
            if digest(legacy)!=state['legacyHash'] or (backup/'installed.legacy.json').exists():raise ValueError('Legacy catalog changed or recovery already exists')
            os.replace(legacy,backup/'installed.legacy.json')
        journal.unlink();return True


if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--project-root',required=True,type=Path);args=parser.parse_args()
    print('Legacy packages migrated; original directories retained in .tye/Backups/Packages.' if migrate(args.project_root) else 'No legacy package catalog.')
