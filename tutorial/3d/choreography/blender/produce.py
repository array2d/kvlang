import argparse
import math
import struct
import subprocess
import time
import wave
from pathlib import Path

directory = Path(__file__).resolve().parent
root = directory.parents[3]

frame_rate = 48
duration = 24
frames = duration * frame_rate
shapes = {
    "/choreography": (frames, 34),
    "/footsteps": (frames, 2, 6),
    "/fabric": (frames, 12, 6),
    "/cameras": (frames, 11),
    "/swallow": (frames, 12),
}


water_impacts = (48, 586)


def contact(feet, impact):
    import numpy
    foot = feet[impact, numpy.argmax(feet[impact, :, 5])]
    assert foot[5] > 0
    return foot[:2], foot[:2] + [-.02, .025]


def read(store, *keys):
    return tuple(subprocess.check_output([root / "bin/kvlang", "call", store, "/lib/choreography/output",
                                          "--read=" + key], cwd=root) for key in keys)


def read_tracks(store):
    import numpy
    return tuple(numpy.frombuffer(data, dtype="float64").reshape(shape)
                 for data, shape in zip(read(store, *shapes), shapes.values()))


def perform(store, verify):
    def run(*arguments):
        subprocess.run(arguments, cwd=root, check=True)

    def execute(prefix):
        keys = [prefix + name for name in shapes]
        before = time.monotonic()
        run("bin/kvlang", "call", store, "/lib/choreography/perform", *("--write=" + key for key in keys))
        print(f"{prefix or '/'} took {time.monotonic() - before:.3f}s", flush=True)
        return read(store, *keys)

    run("bin/rwkernellayout", store, "clang", *sorted((root / "rwkernel").rglob("_*.c")))
    for name in ("stdio/print", "print", "animation/timing", "animation/trajectory"):
        run("bin/kvlanglayout", root / f"stdlib/{name}.kv", store)
    for name in ("dance", "footsteps", "cloth", "camera", "swallow", "perform"):
        run("bin/kvlanglayout", directory.parent / f"{name}.kv", store)
    if verify:
        reference = execute("/interpreted")
    for name in ("dance", "placements", "steps", "cloth", "cinematography", "swallow"):
        run("bin/v9", "compile", store, "/lib/choreography/" + name, "-Werror=partial-fusion")
    result = execute("")
    for index, (path, shape) in enumerate(shapes.items()):
        data = result[index]
        assert len(data) == math.prod(shape) * 8, path
        assert all(map(math.isfinite, memoryview(data).cast("d"))), path
        if verify:
            assert reference[index] == data, path
        print(path, shape, len(data), "bytes")
    assert struct.unpack_from("d", result[0], shapes["/choreography"][1] * 8 * (frames - 1))[0] == (frames - 1) / frame_rate


def assemble(folder, score):
    sequence = sorted(path.name for path in (folder / "frames").glob("*.png"))
    assert sequence == [f"{frame:04}.png" for frame in range(frames)], "Expected all frames in order"
    encoder = ["ffmpeg", "-nostdin", "-xerror", "-v", "error", "-framerate", str(frame_rate),
               "-i", folder / "frames/%04d.png"]
    if score:
        encoder.extend(["-i", score, "-map", "0:v", "-map", "1:a", "-c:a", "aac", "-b:a", "256k"])
    subprocess.run([*encoder, "-t", str(duration), "-vf", "scale=in_range=pc:out_range=tv:out_color_matrix=bt709,format=yuv420p",
                    "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
                    "-c:v", "libx264", "-preset", "slow", "-crf", "15", "-movflags", "+faststart",
                    folder / "choreography.mp4"], check=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    parser.add_argument("--verify", action="store_true")
    parser.add_argument("--render", choices=["METAL", "OPTIX", "CPU"])
    parser.add_argument("--blender", default="blender")
    parser.add_argument("--soundtrack", type=Path)
    parser.add_argument("--portrait", type=Path)
    options = parser.parse_args()
    if options.soundtrack:
        if not options.render:
            parser.error("--soundtrack requires --render")
        with wave.open(str(options.soundtrack)) as source:
            if source.getnframes() != duration * source.getframerate():
                parser.error(f"--soundtrack requires exactly {duration} seconds of PCM audio")
    folder = options.output.resolve()
    folder.mkdir(parents=True)
    store = f"shm://{folder}/library"
    perform(store, options.verify)
    print(store, flush=True)
    if options.render:
        blender = [options.blender, "-b", "--factory-startup", "--python-exit-code", "1", "-P"]
        for impact in water_impacts:
            subprocess.run([*blender, directory / "simulate.py", "--", folder / "water", "320", store, str(impact)], check=True)
        portrait = ["--portrait", options.portrait.resolve()] if options.portrait else []
        subprocess.run([*blender, directory / "render.py", "--", folder / "frames", "--store", store,
                        "--shutter", "0.245", "--device", options.render, "--water", folder / "water",
                        *portrait, "--png", "--width", "2560", "--height", "1080", "--samples", "36", "--stop", str(frames)], check=True)
        assemble(folder, options.soundtrack)


if __name__ == "__main__":
    main()
