"""Finite output-contract cases; no Host processes or timing assumptions."""
import unittest

from RunDefaultResourceHost import require_import_diagnostics


BIND = 'system_host.command_bind_failed'
CAUSE = 'Scene source requested deterministic import failure.'
PENDING = ('runtime.startup_configuration_retirement_pending: '
           'The candidate configuration must return before its codec providers unload.')
EVENTS = '''Host startup events: from=5
event=23 world.plan_build_context: host=42 command=unavailable causes=1/1 truncated=0 owner=4294967295/0/0 truncated=0 subject=2/4294967296/0/0/0
event=24 real.scene.import_requested_failure: Scene source requested deterministic import failure. owner=4294967295/0/0 truncated=0 subject=2/4294967296/0/0/0
Host failure window: from=5 end=25 complete=1 gap=0 more=0 dropped=0 failedEmit=0 budgetRejected=0 pages=1 read=20 printed=2 remainingRevisions=0 truncated=0 outputLimited=0 stalled=0 snapshotFailed=0 windowKnown=1
'''


def output(retained, first_pending, observer=False):
    code = 'runtime.startup_cleanup_blocked' if first_pending else BIND
    message = f'{BIND}: {CAUSE}; cleanup blocked: {PENDING}' if first_pending else CAUSE
    final_code = 'runtime.host_root_retained' if retained else code
    final_message = PENDING if retained else message
    final = (f'start-error: {final_code}: {final_message}' if observer else
             f'TYE bootstrap failed [{final_code}]: {final_message}')
    return f'Host startup failure: code={code} message={message} truncated=0\n{EVENTS}{final}\n'


class ImportDiagnosticTests(unittest.TestCase):
    def test_legal_cleanup_branches(self):
        for observer in (False, True):
            for retained in (False, True):
                for first_pending in (False, True):
                    with self.subTest(observer=observer, retained=retained, first_pending=first_pending):
                        self.assertEqual(require_import_diagnostics(output(retained, first_pending, observer)),
                                         'retained' if retained else 'immediate')

    def test_missing_or_wrong_causes_and_statuses_rejected(self):
        baseline = output(True, True)
        invalid = [
            baseline.replace('event=24 real.scene.import_requested_failure:', 'event=24 unrelated:'),
            baseline.replace(CAUSE, 'Unrelated importer failure.'),
            baseline.replace(PENDING, 'runtime.unrelated_cleanup: not this blocker'),
            baseline.replace('complete=1 gap=0 more=0', 'complete=0 gap=1 more=0'),
            baseline.replace('failedEmit=0 budgetRejected=0', 'failedEmit=1 budgetRejected=0'),
            baseline.replace('truncated=0', 'truncated=1'),
            baseline.replace('TYE bootstrap failed [runtime.host_root_retained]', 'TYE bootstrap failed [unrelated]'),
            baseline.split('TYE bootstrap failed')[0],
            output(False, True).replace('TYE bootstrap failed [runtime.startup_cleanup_blocked]',
                                        'TYE bootstrap failed [system_host.command_bind_failed]'),
        ]
        for text in invalid:
            with self.subTest(text=text):
                with self.assertRaises(AssertionError):
                    require_import_diagnostics(text)


if __name__ == '__main__':
    unittest.main()
