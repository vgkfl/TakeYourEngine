"""Exercise the default executable, using existing test authors only for inputs.

Keep each finite run's project, stdout and callback evidence in the build tree.
No RuntimeControl object is constructed by this runner or its prepare modes.
"""
import argparse
from collections import Counter
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def run(command, directory, env=None, expected=None):
    try:
        result = subprocess.run(command, cwd=directory, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=25)
    except subprocess.TimeoutExpired as error:
        (directory / 'process.log').write_text(str(error.output))
        raise AssertionError(f'bounded process timed out: {directory}') from error
    (directory / 'process.log').write_text(result.stdout)
    if expected is None:
        require(result.returncode == 0, f'{directory}: exit {result.returncode}\n{result.stdout}')
    else:
        require(result.returncode > 0 and expected in result.stdout,
                f'{directory}: expected structured {expected}, exit {result.returncode}\n{result.stdout}')
    return result


def text(path):
    return path.read_text() if path.exists() else ''


def require_import_diagnostics(output):
    bind_code = 'system_host.command_bind_failed'
    cause = 'Scene source requested deterministic import failure.'
    pending = ('runtime.startup_configuration_retirement_pending: '
               'The candidate configuration must return before its codec providers unload.')
    stop_blocked = ('runtime.test_host_stop_blocked: '
                    'The deterministic test blocker retained the Host root.')
    startup = re.findall(r'^Host startup failure: code=(\S+) message=(.*) truncated=0$', output, re.M)
    require(len(startup) == 1, 'missing or truncated original startup failure')
    startup_code, startup_message = startup[0]
    if startup_code == bind_code:
        require(startup_message == cause, 'wrong original Bind cause')
    else:
        require(startup_code == 'runtime.startup_cleanup_blocked' and
                startup_message == f'{bind_code}: {cause}; cleanup blocked: {pending}',
                'startup failure lost exact Bind or initial cleanup reason')
    final = re.findall(r'^TYE bootstrap failed \[([^\]]+)\]: (.*)$', output, re.M)
    final += re.findall(r'^start-error: ([^:]+): (.*)$', output, re.M)
    require(len(final) == 1, 'missing or ambiguous final startup status')
    final_code, final_message = final[0]
    retained = final_code == 'runtime.host_root_retained'
    if retained:
        require(final_message in (pending, stop_blocked),
                'retained startup has wrong cleanup blocker')
    else:
        require(final[0] == startup[0], 'immediate cleanup did not return the original startup failure')
    require('Host startup events:' in output and
            re.search(r'^event=\d+ real\.scene\.import_requested_failure: ' + re.escape(cause) + r' owner=.* truncated=0(?: |$)',
                      output, re.M) and
            'world.plan_build_context: host=' in output and 'command=unavailable' in output and
            'complete=1 gap=0 more=0' in output and 'failedEmit=0 budgetRejected=0' in output,
            'bounded build events lost the actual import cause or diagnostic completeness')
    return 'retained' if retained else 'immediate'


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--host', required=True)
    parser.add_argument('--scene-author', required=True)
    parser.add_argument('--scene-inputs', nargs=16, required=True)
    parser.add_argument('--scope-author', required=True)
    parser.add_argument('--scope-inputs', nargs=6, required=True)
    parser.add_argument('--evidence-root', required=True)
    parser.add_argument('--root-observer')
    parser.add_argument('--default-method')
    parser.add_argument('--execution-mode', choices=['strictStable'])
    parser.add_argument('--case', choices=['scene', 'scene-alternate', 'import-failure',
                                          'config-failure', 'static-and-worlds'])
    args = parser.parse_args()
    require(not args.execution_mode or args.case == 'static-and-worlds',
            'strict mode proof requires the Static and two World callback case')
    base = Path(args.evidence_root).resolve()
    base.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='default-resource-host-', dir=base))
    print(f'evidence: {root}', flush=True)
    binaries = [Path(args.host), Path(args.scene_author), Path(args.scope_author)]
    if args.root_observer:
        binaries.append(Path(args.root_observer))
    binaries += [Path(p) for p in args.scene_inputs + args.scope_inputs if Path(p).is_file()]
    binaries += list((Path(args.host).parent / 'start_methods').glob('tye_default_start_method.*'))
    (root / 'binary-sha256.json').write_text(json.dumps({str(p): hashlib.sha256(p.read_bytes()).hexdigest()
                                                       for p in binaries}, indent=2))
    scene = root / 'scene-template'
    scene.mkdir()
    run([args.scene_author, *args.scene_inputs, '--prepare-host', str(scene)], scene)
    scope = root / 'scope-template'
    scope.mkdir()
    run([args.scope_author, *args.scope_inputs[:5], '--prepare-host',
         args.scope_inputs[5], str(scope)], scope)
    # Do not inherit unrelated test controls from an interactive shell.
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(('TYE_TEST_', 'TYE_REAL_SCENE_'))}
    for case, spawn, version in [('scene', 2, 1), ('scene-alternate', 4, 7),
                                  ('import-failure', 0, 0), ('config-failure', 0, 0)]:
        if args.case and case != args.case:
            continue
        directory = root / case
        shutil.copytree(scene, directory)
        source = directory / 'Project/Assets/Scenes/main.scene'
        source.write_text('FAIL requested importer rollback' if case == 'import-failure'
                          else f'{spawn or 2}:{version or 1}')
        if case == 'config-failure':
            config = json.loads((directory / 'runtime.json').read_text())
            config['schemaVersion'] = 0
            (directory / 'runtime.json').write_text(json.dumps(config))
        view, owner = directory / 'view.trace', directory / 'owner.trace'
        actual_env = dict(env, TYE_REAL_SCENE_VIEW_TRACE=str(view), TYE_REAL_SCENE_OWNER_TRACE=str(owner))
        expected = {'import-failure': 'real.scene.import_requested_failure',
                    'config-failure': 'runtime_config.schema_invalid'}.get(case)
        result = run([args.host, '--runtime-config', str(directory / 'runtime.json'), '--epochs', '3'],
            directory, actual_env, expected)
        if case == 'import-failure':
            print(f'import-failure branch: {require_import_diagnostics(result.stdout)}', flush=True)
        trace = text(owner)
        rows = [tuple(map(int, row.split())) for row in text(view).splitlines()]
        if expected:
            require(not rows and 'V' not in trace, f'{case}: failed input executed a consumer')
            require(trace.count('O') == trace.count('X') and trace.count('D') == trace.count('R'),
                    f'{case}: failed startup retained Scene ownership: {trace}')
        else:
            require(len(rows) == 6 and all(len(row) == 7 for row in rows), f'{case}: expected six World callbacks')
            require(len({row[:2] for row in rows}) == 2 and all(row[1] > 0 for row in rows),
                    f'{case}: distinct live Worlds not observed')
            require(sorted(Counter(row[:2] for row in rows).values()) == [3, 3],
                    f'{case}: expected three callbacks per World (trace has no Epoch column)')
            require(len({row[2:5] for row in rows}) == 1 and rows[0][3] > 0 and rows[0][4] > 0,
                    f'{case}: shared readonly identity/revision inconsistent')
            require(all(row[5:] == (spawn, version) for row in rows), f'{case}: actual input not consumed')
            require(trace.count('D') == trace.count('R') == 1 and
                    trace.count('V') == trace.count('v') == len(rows) and
                    trace.count('O') == trace.count('X') == 1 and trace.endswith('X'),
                    f'{case}: payload/guard/owner cleanup mismatch: {trace}')
        print(f'{case}: callbacks={len(rows)}, owner={trace}', flush=True)
        if case == 'import-failure' and args.root_observer:
            require(args.default_method, 'root observation requires the actual default method')
            persistent = root / 'import-failure-persistent'
            shutil.copytree(scene, persistent)
            (persistent / 'Project/Assets/Scenes/main.scene').write_text('FAIL requested importer rollback')
            persistent_env = dict(env, TYE_REAL_SCENE_VIEW_TRACE=str(persistent / 'view.trace'),
                                  TYE_REAL_SCENE_OWNER_TRACE=str(persistent / 'owner.trace'))
            result = run([args.root_observer, 'default-project-failure-root', args.host,
                          args.default_method, str(persistent / 'runtime.json'), str(persistent)],
                         persistent, persistent_env)
            branch = require_import_diagnostics(result.stdout)
            require(f'observed-branch: {branch}' in result.stdout,
                    'observer evidence does not match actual final cleanup branch')
            require(not text(persistent / 'view.trace'), 'failed startup ran consumer callbacks')
            persistent_owner = text(persistent / 'owner.trace')
            require(persistent_owner == 'OX', f'failed startup owner lifetime: {persistent_owner}')
            print(f'import-failure-persistent: {result.stdout}', flush=True)
    if args.case and args.case != 'static-and-worlds':
        return
    directory = root / 'static-and-worlds'
    shutil.copytree(scope, directory)
    if args.execution_mode:
        config_path = directory / 'runtime.json'
        config = json.loads(config_path.read_text())
        config.setdefault('scheduler', {})['executionMode'] = args.execution_mode
        config_path.write_text(json.dumps(config))
    view, owner = directory / 'consumer.trace', directory / 'provider.trace'
    actual_env = dict(env, TYE_TEST_STABLE_VIEW='1', TYE_TEST_VIEW_SHAPE='1',
                      TYE_TEST_VIEW_COLD='1', TYE_TEST_CODEC_TRACE=str(owner),
                      TYE_TEST_VIEW_CONSUMER_TRACE=str(view))
    result = run([args.host, '--runtime-config', str(directory / 'runtime.json'), '--epochs', '3'], directory, actual_env)
    rows = [row.split() for row in text(view).splitlines()]
    require(len(rows) == 9 and all(len(row) == 9 and row[0] == 'cold' and float(row[8]) == 60 for row in rows),
            'Static/A/B must each consume real input sum=60 in each Epoch')
    if args.execution_mode:
        require(re.search(r'Host execution: mode=strictStable orderVersion=1 orderFingerprint=\d+ commands=[1-9]\d*', result.stdout),
                'default Host did not report strict command execution')
        order = [tuple(row[2:4]) for row in rows]
        require(order[:3] == order[3:6] == order[6:9], 'strict scope callback order changed between Epochs')
    scopes = {tuple(row[2:4]) for row in rows}
    require(len(scopes) == 3 and sum(int(scope[1]) == 0 for scope in scopes) == 1,
            'expected one Static and two valid World identities')
    shared = {tuple(row[4:6]) for row in rows}
    independent = {tuple(row[6:8]) for row in rows}
    require(len(shared) == 1 and len(independent) == 3 and not shared.intersection(independent),
            'scope sharing/independent resource identity mismatch')
    require(all(sorted(int(row[1]) for row in rows if tuple(row[2:4]) == scope) == [1, 2, 3]
                for scope in scopes), 'scope commands did not run three times')
    trace = text(owner)
    require(trace.count('D') == trace.count('R') == 4 and trace.count('V') == trace.count('v') == 36
            and trace.count('X') == 1 and trace.endswith('X') and '!' not in trace and 'T' not in trace,
            f'Static/A/B payload/guard/provider cleanup mismatch: {trace}')
    print(f'Static/A/B: 9 callbacks, 4 payloads, 36 guards returned; provider={trace}', flush=True)


if __name__ == '__main__':
    main()
