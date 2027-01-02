import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROGRAM = ROOT / "bin/kvlang"


def command(*arguments, source="", failure=False, cwd=ROOT, environment=None):
    result = subprocess.run(arguments, cwd=cwd, input=source.encode(), capture_output=True, timeout=90, env=environment)
    if (result.returncode != 0) != failure or result.returncode < 0:
        raise AssertionError((arguments, result.returncode, result.stderr.decode(errors="replace")))
    return result


def layout(store, folder, *names):
    for name in names:
        command("bin/kvlanglayout", ROOT / folder / f"{name}.kv", store)


def register(store, *libraries):
    command("bin/rwkernellayout", store, "clang", *sorted((ROOT / "rwkernel").rglob("_*.c")))
    layout(store, "stdlib", "stdio/print", "print", *libraries)


def compile_functions(store, *required):
    result = command("bin/v9", "compile", store, "/lib/", "--rwfunc-only")
    for name in required:
        assert f"/lib/{name}/cpu/".encode() in result.stdout, (name, result.stderr)
