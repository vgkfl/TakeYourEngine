"""A domain-external Host fault must terminate with its fixed diagnostic."""
import resource
import argparse
import signal
import subprocess

resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
parser = argparse.ArgumentParser()
parser.add_argument("binary")
parser.add_argument("--diagnostic", default="Host allocation failed outside a recovery domain")
options, arguments = parser.parse_known_args()
arguments = arguments or ["--fatal-oom"]
run = subprocess.run([options.binary, *arguments], capture_output=True, text=True, timeout=8)
assert run.returncode == -signal.SIGABRT, (run.returncode, run.stdout, run.stderr)
assert options.diagnostic in run.stderr, run.stderr
print("Domain-external failure terminated at the explicit Host boundary.")
