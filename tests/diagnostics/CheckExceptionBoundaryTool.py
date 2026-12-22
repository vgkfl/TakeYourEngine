import importlib.util
import json
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('boundaries', root / 'tools/diagnostics/CheckExceptionBoundaries.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
compiler = sys.argv[1]
sysroot = ['-isysroot', sys.argv[2]] if len(sys.argv) > 2 and sys.argv[2] else []
run = subprocess.run([compiler, *sysroot, '-std=c++20', '-fsyntax-only', '-Xclang', '-ast-dump=json',
    '-Xclang', '-ast-dump-filter=TyeBoundaryLintFixture', str(root / 'tests/fixtures/ExceptionBoundaryFixture.cpp')],
    capture_output=True, text=True)
assert run.returncode == 0, run.stderr
result = module.inspect(list(module.documents(run.stdout)))
names = {item['function'] for item in result['findings']}
assert {'Direct', 'CatchAllocation', 'operator()', 'ImplicitConversion', 'StringFailure'} <= names, result
assert 'Guarded' not in names, result
assert 'ExplicitlyFallible' not in names, result
assert any(item['function'] == 'Indirect' for item in result['unresolved']), result
print('AST gate detects escapes, nested lambdas, conversions and catch allocations; guarded calls pass; indirect calls stay explicit.')
