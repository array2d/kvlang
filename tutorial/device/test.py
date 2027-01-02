import errno
import os
from pathlib import Path
import re
import select
import struct
import subprocess
import sys
import tempfile
import wave

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tutorial.support.commands import PROGRAM, command, layout, register
from tutorial.support.kvspace import read


def check_music(store, temporary):
    register(store, "stdio/stream/input", "string/manipulation", "networld/fs/binary", "music/music")
    layout(store, "tutorial/device", "music")
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def loadpulse() -> (*[]uint8 #wave) {
    *wave = networld/fs/readbytes("pulse.wav")
}
def samplemusic() -> (/device/) {
    music/playing() -> (/device/, active:bool)
    println(vthread/_vid(), active)
    (line:[]char/utf32, more:bool) = stdio/stream/readline()
    _assert(more)
}
def musiccontrols(*[]uint8 #wave) -> (/device/) {
    /device/ = music/play(*wave)
    samplemusic() -> (/device/)
    music/pause() -> (/device/)
    samplemusic() -> (/device/)
    music/resume() -> (/device/)
    samplemusic() -> (/device/)
    music/stop() -> (/device/)
    samplemusic() -> (/device/)
    /device/ = music/play(*wave)
    /device/ = music/play(*wave)
}
def finishmusic(*[]uint8 #wave) -> (/device/) {
    /device/ = music/play(*wave)
    while (true) {
        music/playing() -> (/device/, active:bool)
        if (active == false) { break }
    }
    println(vthread/_vid())
}
""")
    path = temporary / "pulse.wav"
    pulse = struct.pack("<hh", 12345, -12345)
    samples = pulse + bytes(4 * 23999) + pulse
    with wave.open(str(path), "wb") as output:
        output.setparams((2, 2, 48000, 0, "NONE", "uncompressed"))
        output.writeframes(samples)
    original = path.read_bytes()
    call = PROGRAM, "call", store
    command(*call, "/lib/loadpulse", "--write=/pulse", cwd=temporary)
    environment = dict(os.environ, SDL_AUDIODRIVER="dummy", SDL_AUDIO_DRIVER="dummy",
                       SDL_VIDEODRIVER="disabled", SDL_VIDEO_DRIVER="disabled")

    playback = command(PROGRAM, "run", store, "/lib/player/listen", path,
                       source="pause\nresume\nstop\n", environment=environment)
    assert playback.stdout == b"true\nfalse\ntrue\n", playback
    path.unlink()

    def snapshot(identifier):
        music = f"/device/music/@uint64:{identifier}"
        return read(store, music + "/playing", music + "/paused")

    with subprocess.Popen([*call, "/lib/musiccontrols", "--read=/pulse"], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True, env=environment) as player:
        for playing, paused in ((True, False), (False, True), (True, False), (False, False)):
            assert select.select([player.stdout], [], [], 10)[0], "music controls stalled"
            identifier, active = player.stdout.readline().split()
            assert active == str(playing).lower()
            assert snapshot(identifier) == (bytes([playing]), bytes([paused]))
            print("", file=player.stdin, flush=True)
        assert player.wait(timeout=10) == 0
    stopped = b"\0", b"\0"
    assert snapshot(identifier) == stopped
    play = *call, "/lib/music/play", "--read=/pulse"
    suspended = command(*play, "--pauseafterinstructions=2", environment=environment, failure=True)
    assert b"[active-music]" in suspended.stderr, suspended.stderr
    assert snapshot(int(re.search(rb"vid=(\d+)", suspended.stderr)[1])) == stopped
    for action in ("pause", "resume"):
        failure = command(*call, "/lib/music/" + action, environment=environment, failure=True)
        assert os.strerror(errno.ENODEV).encode() in failure.stderr, failure.stderr
    unavailable = dict(environment, SDL_AUDIODRIVER="disabled", SDL_AUDIO_DRIVER="disabled")
    failure = command(*play, environment=unavailable, failure=True)
    assert os.strerror(errno.ENODEV).encode() in failure.stderr, failure.stderr
    capture = str(temporary / "pulse.raw")
    disk = dict(environment, SDL_AUDIODRIVER="disk", SDL_AUDIO_DRIVER="disk",
                SDL_DISKAUDIOFILE=capture, SDL_AUDIO_DISK_OUTPUT_FILE=capture)
    finished = command(*call, "/lib/finishmusic", "--read=/pulse", environment=disk, cwd=temporary)
    assert snapshot(int(finished.stdout)) == stopped
    assert samples in Path(capture).read_bytes()
    assert read(store, "/pulse") == (original,)
    for invalid in (b"", b"invalid", original[:-4]):
        path.write_bytes(invalid)
        command(*call, "/lib/loadpulse", "--write=/pulse", cwd=temporary)
        failure = command(*play, environment=environment, failure=True)
        assert os.strerror(errno.EBADMSG).encode() in failure.stderr, failure.stderr
    print("PASS headless WAV playback, pause, resume, stop, replacement, final samples, cleanup and malformed input")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check_music(f"shm://{directory}/music", Path(directory))
