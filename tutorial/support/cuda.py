from contextlib import contextmanager
from pathlib import Path
import select
import subprocess

runner = Path(__file__).resolve().parents[2] / "bin/kvlang"


@contextmanager
def holder(store, statistics=None):
    command = [runner, "holder", store]
    if statistics is not None:
        command.append("--statistics")
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=statistics, text=True)
    try:
        if not select.select([process.stdout], [], [], 20)[0] or process.stdout.readline().strip() != f"holder ready {store}":
            raise RuntimeError("CUDA holder did not start")
        yield process
    finally:
        process.terminate()
        if process.wait(timeout=15):
            raise RuntimeError("CUDA holder did not exit cleanly")
        process.stdout.close()
