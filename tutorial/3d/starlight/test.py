import argparse
import math
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

directory = Path(__file__).resolve().parent
project = directory.parents[2]
sys.path.insert(0, str(project))
from tutorial.support.kvspace import read

frames = 1188
widths = {"positions": 60, "orientations": 80, "motion": 73, "cloth": 72, "camera": 11, "flight": 12}


def rehearsal(folder):
    with (folder / "solo.float64").open("wb") as motion, (folder / "channels.float64").open("wb") as channels:
        for frame in range(frames):
            seconds = frame / 60
            x = 0.2 * math.sin(seconds)
            angle = 0.6 * math.cos(seconds)
            motion.write(struct.pack("<8d", x, 0, 0, 0, 0, 0, math.sin(angle / 2), math.cos(angle / 2)))
            motion.write(struct.pack("<4d", 0, 0, 0, 1) * 19)
            channels.write(struct.pack("<5d", seconds, x * 0.84, 0, 0, angle) + bytes(68 * 8))


def verify(folder, store):
    def run(program, *arguments):
        return subprocess.check_output([project / "bin" / program, *arguments], cwd=folder, timeout=240)

    def perform():
        run("kvlang", "call", store, "/lib/starlight/sequence", "--read=/actor/",
            "--write=/positions", "--write=/orientations")
        run("kvlang", "call", store, "/lib/starlight/plan", "--read=/bones", "--write=/motion",
            "--write=/cloth", "--write=/camera", "--write=/flight")
        data = read(store, *["/" + key for key in widths])
        for key, track in zip(widths, data):
            assert len(track) == frames * widths[key] * 8, key
            assert all(map(math.isfinite, memoryview(track).cast("d"))), key
        return dict(zip(widths, data))

    run("rwkernellayout", store, "clang", *sorted((project / "rwkernel").rglob("_*.c")))
    for name in ("stdio/print", "print", "networld/fs/binary", "skeleton/skeleton", "animation/timing", "animation/trajectory"):
        run("kvlanglayout", project / f"stdlib/{name}.kv", store)
    for name in ("tracks", "solo", "characters", "expression", "cloth", "camera", "swallow", "plan"):
        run("kvlanglayout", directory / f"{name}.kv", store)
    run("kvlang", "run", store, "/lib/starlight/load")
    run("kvlang", "call", store, "/lib/starlight/channels", "--write=/bones")
    run("kvlang", "call", store, "/lib/starlight/princess", "--write=/actor/")
    characters = run("kvlang", "run", store, "/lib/starlight/preview")
    original = perform()
    for name in ("skeleton/4", "skeleton/forward", "starlight/expression", "starlight/cloth", "starlight/camera", "starlight/swallow"):
        run("v9", "compile", store, "/lib/" + name, "-Werror=partial-fusion")
    assert characters == run("kvlang", "run", store, "/lib/starlight/preview")
    compiled = perform()
    for name in widths:
        assert compiled[name] == original[name], name
    shots = memoryview(compiled["camera"]).cast("d")[10::11]
    cuts = [index for index in range(frames) if index == 0 or shots[index] != shots[index - 1]]
    assert cuts == [0, 126, 267, 408, 492, 633, 718, 775, 860, 1040], cuts
    assert [shots[index] for index in cuts] == list(range(10))
    print(characters.decode().strip())
    print(f"PASS {frames} frames, {len(cuts)} shots, {len(compiled)} identical interpreter and v9 tracks")
    return compiled


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--input-directory", type=Path)
    options = parser.parse_args()
    with TemporaryDirectory() as temporary:
        folder = Path(temporary)
        if not options.input_directory:
            rehearsal(folder)
        verify(options.input_directory or folder, f"shm://{folder}/starlight")


if __name__ == "__main__":
    main()
