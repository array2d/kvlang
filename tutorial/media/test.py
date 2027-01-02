import io
import math
import shutil
import struct
import subprocess
import sys
import wave
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tutorial.support.commands import PROGRAM, command, layout, register
from tutorial.support.kvspace import read


def prepare(store):
    register(store, "string/manipulation", "networld/binary", "math/signal/processing", "media/audio/wave", "media/video/frame")
    layout(store, "tutorial/media", "audio", "video")
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def seed() -> (*[]float64 #samples, *[]float64 #history) {
    *samples = [1.0, -1.0, 0.0, 0.0, 0.0, 0.25, 0.0, 0.0]
    *history = [0.0, 0.0]
}
def prefix() -> (*[]float64 #samples, *[]float64 #history) {
    math/signal/lowpass(0.5, 0, 2) -> (*samples, *history)
}
def suffix() -> (*[]float64 #samples, *[]float64 #history) {
    math/signal/lowpass(0.5, 2, 4) -> (*samples, *history)
}
def passthrough(*'[int64]'[]char/utf32 #arguments) -> () {
    clip/:media/audio/Clip/ = media/audio/decodewave(networld/fs/readbytes((*arguments)/0))
    print(media/audio/encodewave(clip/))
}
def byte_at(*[]uint8 #pixels, *int64 #index) -> (*int64 #result) {
    pixel:uint8 = (*pixels)[1]
    *result = _int64(pixel) + _int64((*pixels)[*index])
}
def divide_at(*[]uint8 #pixels, *int64 #index) -> (*float64 #result) {
    pixel:uint8 = (*pixels)[*index]
    *result = _float64(pixel) ÷ 2.0
}
def byte_update() -> (*[]uint8 #pixels) {
    count:int64 = ndarray/_numel(*pixels)
    _assert(count > 0)
    index:int64 = 0
    while (index < count) {
        pixel:uint8 = (*pixels)[1]
        (*pixels)[index × 2] = pixel
        index = index + 1
    }
}
def byte_test(*'[int64]'[]char/utf32 #arguments) -> () {
    pixels:[]uint8 = networld/fs/readbytes((*arguments)/0)
    println(byte_at(pixels, 0), divide_at(pixels, 1))
    if (kvspace/_listlen(*arguments/) == 1) {
        println(byte_at(pixels, 2))
    } else {
        byte_update() -> (pixels)
    }
}
def clipped() -> () {
    samples:[]float64 = [-2.0, -0.0000152587890625, 0.0000152587890625, 2.0]
    print(audio/_encodewave(samples, 44100, 1))
}
""")


def filter_blocks(store):
    def run(function):
        command(PROGRAM, "call", store, "/lib/" + function, "--write=/samples", "--write=/history")
        samples, history = read(store, "/samples", "/history")
        return struct.unpack("8d", samples), struct.unpack("2d", history)

    run("seed")
    assert run("prefix") == ((0.5, -0.5, 0.25, -0.25, 0.0, 0.25, 0.0, 0.0), (0.25, -0.25))
    assert run("suffix") == ((0.5, -0.5, 0.25, -0.25, 0.125, 0.0, 0.0625, 0.0), (0.0625, 0.0))


def wave16(rate, channels, samples):
    data = io.BytesIO()
    with wave.open(data, "wb") as output:
        output.setparams((channels, 2, rate, 0, "NONE", ""))
        output.writeframes(struct.pack(f"<{len(samples)}h", *samples))
    return data.getvalue()


def filtered(rate, channels, samples, cutoff):
    weight = 1 - math.exp(-2 * math.pi * cutoff / rate)
    history = list(samples[:channels])
    for index, sample in enumerate(samples):
        channel = index % channels
        history[channel] = history[channel] * (1 - weight) + sample * weight
        magnitude = math.floor(abs(history[channel]) + 0.5)
        yield int(math.copysign(magnitude, history[channel]))


def audio(run, path):
    assert command(*run, "/lib/clipped").stdout == wave16(44100, 1, [-32768, -1, 1, 32767])
    for rate, channels, samples in [
        (8000, 1, []),
        (22050, 1, [0] * 17),
        (44100, 1, [0, -32768, 32767, 0, 0] * 11),
        (48000, 2, [0, 300, 20000, -4000, -32768, 32767, 0, 1000] * 17),
    ]:
        original = wave16(rate, channels, samples)
        path.write_bytes(original)
        assert command(*run, "/lib/passthrough", path).stdout == original
        levels = command(*run, "/lib/tutorial/media/levels", path).stdout.split()
        frames = len(samples) // channels
        assert list(map(int, levels[:4])) == [rate, channels, frames, frames * 10**9 // rate]
        peak = max(map(abs, samples), default=0) / 32768
        root_mean_square = math.sqrt(sum(x * x for x in samples) / max(1, len(samples))) / 32768
        assert float(levels[4]) == peak and math.isclose(float(levels[5]), root_mean_square, rel_tol=1e-12)
        expected = wave16(rate, channels, list(filtered(rate, channels, samples, 750)))
        for block in ("1", "7", "512"):
            assert command(*run, "/lib/tutorial/media/audio", path, "750", block).stdout == expected
    paused = command(*run, "--pauseafterinstructions=900", "/lib/tutorial/media/audio", path, "750", "7")
    assert paused.stderr.startswith(b"paused vid=")
    resumed = command(PROGRAM, "resume", run[-1], paused.stderr.split(b"=")[1].strip())
    assert paused.stdout + resumed.stdout == expected
    for arguments in [("0", "8"), ("24001", "8"), ("1000", "0")]:
        assert not command(*run, "/lib/tutorial/media/audio", path, *arguments, failure=True).stdout
    extra = b"JUNK\x01\0\0\0Z\0"
    path.write_bytes(b"RIFF" + struct.pack("<I", len(original) - 8 + len(extra)) + original[8:12] + extra + original[12:])
    assert command(*run, "/lib/passthrough", path).stdout == original
    for damaged in [b"", original[:10], original[:-1], original[:20] + b"\x03" + original[21:],
                    original[:32] + b"\x02" + original[33:], original[:40] + b"\xff" * 4 + original[44:]]:
        path.write_bytes(damaged)
        assert not command(*run, "/lib/passthrough", path, failure=True).stdout
    return expected


def check_byte_failures(run, path):
    path.write_bytes(b"\x80\xff")
    locations = []
    for arguments, function, pixels in [((), b"byte_at", b"\x80\xff"), (("update",), b"byte_update", b"\xff\xff")]:
        failed = command(*run, "/lib/byte_test", path, *arguments, failure=True)
        assert failed.stdout == b"383 127.5\n", failed
        identifier, location = failed.stderr.splitlines()
        assert identifier.startswith(b"vid=") and location.startswith(b"/lib/" + function + b"/.text/"), failed
        stack = f"/vthread/@uint64:{int(identifier[4:])}"
        assert read(run[-1], stack + "/@uint32:2/pixel", stack + "/@uint32:1/pixels") == (b"\xff", pixels)
        locations.append(location)
    return locations


def video(run, path):
    for width, height, frames in [(1, 1, 0), (1, 3, 2), (4, 2, 8), (5, 4, 9)]:
        size = width * height * 3
        data = bytes((index * 7) % 256 for index in range(size * frames))
        path.write_bytes(data)
        mirror = b"".join(data[row + column:row + column + 3]
                          for row in range(0, len(data), width * 3) for column in reversed(range(0, width * 3, 3)))
        timeline = []
        for frame in range(frames):
            pixels = data[frame * size:(frame + 1) * size]
            weighted = sum(sum(pixels[channel::3]) * weight for channel, weight in enumerate([2126, 7152, 722]))
            level = (weighted + width * height * 5000) // (width * height * 10000)
            timeline.append(f"{frame} {frame * 1001 * 10**9 // 30000} {level}\n")
        arguments = [*run, "/lib/tutorial/media/video", path, str(width), str(height)]
        for block in ("1", "7", "16"):
            assert command(*arguments, block).stdout == mirror
            assert command(*arguments, block, "30000", "1001").stdout.decode() == "".join(timeline)
    for dimensions in [("0", "4", "1"), ("1", "-1", "8"), ("5", "4", "0"), ("5", "4", "1", "24", "0")]:
        assert not command(*run, "/lib/tutorial/media/video", path, *dimensions, failure=True).stdout
    path.write_bytes(data[:-1])
    assert not command(*arguments, "7", failure=True).stdout
    return data, mirror, f"{width}x{height}"


def verify_ffmpeg(audio_data, video_data):
    def convert(data, *arguments):
        return subprocess.run(["ffmpeg", "-v", "error", *arguments, "pipe:1"], input=data, capture_output=True,
                              check=True, timeout=30).stdout

    assert convert(audio_data, "-i", "pipe:0", "-f", "s16le") == audio_data[44:]
    data, mirror, size = video_data
    raw = ["-f", "rawvideo", "-pix_fmt", "rgb24"]
    source = [*raw, "-s:v", size, "-framerate", "30000/1001", "-i", "pipe:0"]
    assert convert(data, *source, "-vf", "hflip", *raw) == mirror
    movie = convert(mirror, *source, "-c:v", "ffv1", "-pix_fmt", "bgr0", "-f", "matroska")
    assert convert(movie, "-i", "pipe:0", *raw) == mirror
    print("FFmpeg verified WAVE samples, RGB24 mirror and lossless FFV1 round trip")


def main():
    with TemporaryDirectory() as folder:
        store = f"shm://{folder}/space"
        prepare(store)
        failures = []
        for mode in ("interpreter", "v9"):
            if mode == "v9":
                published = command("bin/v9", "compile", store, "/lib/", "--rwfunc-only").stdout
                for name in ("math/signal/_levels/cpu", "math/signal/lowpass/.region", "media/video/mirror/.region",
                             "media/video/mean_luma/.region", "_byte_at/cpu", "_divide_at/cpu", "byte_update/.region"):
                    assert f"/lib/{name}/".encode() in published, name
            filter_blocks(store)
            run = [PROGRAM, "run", store]
            audio_data = audio(run, Path(folder) / "pulse.wav")
            video_data = video(run, Path(folder) / "frames.rgb")
            failures.append(check_byte_failures(run, Path(folder) / "pair.rgb"))
            print(f"Media passed with {mode}, including cross-process state and resume")
        assert failures[0] == failures[1]
        if shutil.which("ffmpeg"):
            verify_ffmpeg(audio_data, video_data)


if __name__ == "__main__":
    main()
