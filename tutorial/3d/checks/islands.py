import errno
import os
import re
import select
import struct
import subprocess

from checks import graphics
from tutorial.support.commands import PROGRAM, ROOT, command, compile_functions, layout
from tutorial.support.kvspace import read


def prepare_game(store):
    graphics.prepare(store)
    graphics.window(store)
    layout(store, "tutorial/3d/islands", "lighting", "assets", "controls", "draw", "play")
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def selectmotion() -> () {
    scene/:islands/Scene/ = {
        idle/={mesh=1 samples=7 frequency=4.0}
        running/={mesh=2 samples=5 frequency=6.0}
        jumping/={mesh=3 samples=1 frequency=2.0}
        cheering/={mesh=4 samples=3 frequency=8.0}
    }
    player/:islands/Player/ = {time=2.25 angle=1.0 view/={heading=2.0}}
    (mesh:int64, frame:int64, angle:float64) = islands/pose(scene/, player/)
    _assert(mesh == 1 && frame == 2 && angle == 1.0)
    player/running = true
    (mesh, frame, angle) = islands/pose(scene/, player/)
    _assert(mesh == 2 && frame == 3 && angle == 1.0)
    player/y = 0.25
    (mesh, frame, angle) = islands/pose(scene/, player/)
    _assert(mesh == 3 && frame == 0 && angle == 1.0)
    player/score = 3
    player/collected = 1.75
    (mesh, frame, angle) = islands/pose(scene/, player/)
    _assert(mesh == 4 && frame == 1 && angle == 2.0)
}
def race() -> () {
    player/:islands/Player/ = {x=2.0, z=-26.5, score=2}
    islands/advance(0.02, 0.0, 1.0, true) -> (player/)
    count:int64 = 0
    while (count < 50) {
        islands/advance(0.02, 0.0, 1.0, false) -> (player/)
        count = count + 1
    }
    _assert(player/y == 0.0 && player/z < -31.0)
    player/ = {x=2.0, z=-28.5, score=2}
    count = 0
    while (count < 16) {
        islands/advance(0.05, 0.0, 0.0, false) -> (player/)
        count = count + 1
    }
    _assert(player/x == 5.0 && player/z == -16.0 && player/score == 2)
    player/ = {x=-1.0, z=-40.0, score=2}
    islands/advance(0.02, 0.0, 1.0, false) -> (player/)
    _assert(player/score == 3)
}

def sampleknight() -> (*[+]float32 #vertices, *[]uint8 #texture) {
    binary:[]uint8 = networld/fs/readbytes("tutorial/3d/islands/models/knight.glb")
    (*vertices, *texture, duration:float64) = gltf/animation(binary, "Running_A", 6)
    _assert(duration > 0.79 && duration < 0.81)
}

def unsupported() -> () {
    binary:[]uint8 = networld/fs/readbytes("tutorial/3d/islands/models/knight.glb")
    (vertices:[+]float32, texture:[]uint8, duration:float64) = gltf/animation(binary, "missing", 1)
}

def malformed() -> () {
    (vertices:[+]float32, texture:[]uint8) = gltf/load("tutorial/3d/islands/play.kv")
}

def excessiveframes() -> () {
    binary:[]uint8 = networld/fs/readbytes("tutorial/3d/islands/models/knight.glb")
    (vertices:[+]float32, texture:[]uint8, duration:float64) = gltf/animation(binary, "Running_A", 2147483647)
}

def parked() -> (/device/) {
    /device/ = device/_createwindow("KVLang pause", 480, 270)
    device/_closewindow() -> (/device/)
}

def badkey() -> (/device/) {
    /device/ = window/open("KVLang invalid input", 480, 270)
    down:bool = keyboard/down(/device/, "not a scancode")
}

def show() -> (/device/) {
    /device/ = window/open("Knot Isles test", 640, 360)
    scene/:islands/Scene/ = islands/load(/device/)
    player/:islands/Player/ = islands/spawn()
    count:int64 = 0
    while (count < 6) {
        window/poll() -> (/device/, frame/:window/Frame/)
        _assert(frame/open && frame/width == 640 && frame/height == 360 && frame/seconds >= 0.0)
        islands/update(/device/, frame/seconds) -> (player/)
        islands/draw(/device/, scene/, player/, 1.77777777778)
        count = count + 1
    }
    println(vthread/_vid())
    window/close() -> (/device/)
}
""")


def check_game(store):
    command(PROGRAM, "run", store, "/lib/selectmotion")
    command(PROGRAM, "run", store, "/lib/race")
    command(PROGRAM, "call", store, "/lib/sampleknight", "--write=/frames", "--write=/skin")
    vertices, texture = read(store, "/frames", "/skin")
    assert texture.startswith(b"\x89PNG\r\n\x1a\n")
    frame_size = len(vertices) // 6
    assert frame_size > 0 and frame_size % (3 * 12 * 4) == 0
    assert vertices[:frame_size] != vertices[frame_size:2 * frame_size]
    for vertex in struct.iter_unpack("12f", vertices):
        assert all(-3 < value < 3 for value in vertex[:3]), vertex
        assert 0.98 < sum(value ** 2 for value in vertex[3:6]) < 1.02, vertex
    result = command(PROGRAM, "run", store, "/lib/unsupported", failure=True)
    assert b"missing animation" in result.stderr, result.stderr
    command(PROGRAM, "run", store, "/lib/malformed", failure=True)
    result = command(PROGRAM, "run", store, "/lib/excessiveframes", failure=True)
    assert os.strerror(errno.EOVERFLOW).encode() in result.stderr, result.stderr
    print("PASS glTF clips, independent sample counts, texture, invalid assets, jump, checkpoint and finish")


def check_window(store, expected_renderer):
    run = PROGRAM, "run", store
    paused = command(*run, "--pauseafterinstructions=1", "/lib/parked", failure=True)
    assert b"[active-window]" in paused.stderr, paused.stderr
    invalid = command(*run, "/lib/badkey", failure=True)
    assert b"/lib/keyboard/1/.text/[1,0]" in invalid.stderr, invalid.stderr
    assert os.strerror(errno.EINVAL).encode() in invalid.stderr, invalid.stderr
    identifier = int(command(*run, "/lib/show").stdout)
    for failure in (paused, invalid):
        previous = int(re.search(rb"vid=(\d+)", failure.stderr)[1])
        assert previous != identifier
        assert read(store, f"/device/window/@uint64:{previous}/open") == (b"\0",)
    window = f"/device/window/@uint64:{identifier}"
    opened, renderer = read(store, window + "/open", window + "/renderer")
    assert opened == b"\0"
    name = renderer.decode("utf-32-le")
    assert name and expected_renderer in name, name
    for device, count in (("keyboard", 512), ("mouse", 5)):
        for state in ("down", "pressed", "released"):
            (snapshot,) = read(store, f"/device/{device}/@uint64:{identifier}/{state}")
            assert snapshot == bytes(count)
    print(f"PASS {name} window, device snapshots, live game draw and window cleanup")


def check_x11_input(store):
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def controls() -> (/device/) {
    /device/ = window/open("KVLang device test", 480, 270)
    println(vthread/_vid())
    while (true) {
        (line:[]char/utf32, more:bool) = stdio/_readline()
        if (more == false) { break }
        window/poll() -> (/device/, frame/:window/Frame/)
        (x:float64, y:float64) = mouse/wheel(/device/)
        println(keyboard/down(/device/, "W"), keyboard/pressed(/device/, "W"), keyboard/released(/device/, "W"),
                mouse/down(/device/, "left"), mouse/pressed(/device/, "left"), mouse/released(/device/, "left"), y > 0.0)
    }
    window/close() -> (/device/)
}
""")
    with subprocess.Popen([PROGRAM, "run", store, "/lib/controls"], cwd=ROOT, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True) as reader:
        def response():
            assert select.select([reader.stdout], [], [], 10)[0], "device test stalled"
            return reader.stdout.readline().strip()

        identifier = int(response())
        window = command("xdotool", "search", "--onlyvisible", "--name", "^KVLang device test$").stdout.decode().strip()
        command("xdotool", "windowfocus", "--sync", window, "mousemove", "--window", window, "100", "100")

        def sample(expected):
            print("", file=reader.stdin, flush=True)
            actual = response()
            assert actual == expected, actual
            paths = [f"/device/{device}/@uint64:{identifier}/down" for device in ("keyboard", "mouse")]
            keys, buttons = read(store, *paths)
            assert bool(keys[26]) == (actual.split()[0] == "true")
            assert bool(buttons[0]) == (actual.split()[3] == "true")

        sample("false false false false false false false")
        command("xdotool", "keydown", "w", "mousedown", "1")
        sample("true true false true true false false")
        sample("true false false true false false false")
        command("xdotool", "keyup", "w", "mouseup", "1", "click", "4")
        sample("false false true false false true true")
        command("xdotool", "key", "w", "click", "1")
        sample("false true true false true true false")
        command("xdotool", "keydown", "w", "mousedown", "1")
        sample("true true false true true false false")
        command("xdotool", "keyup", "w", "mouseup", "1")
        reader.stdin.close()
        assert reader.wait(timeout=10) == 0
    for device, count in (("keyboard", 512), ("mouse", 5)):
        assert read(store, f"/device/{device}/@uint64:{identifier}/down") == (bytes(count),)
    print("PASS X11 keyboard, mouse, wheel and same-frame taps through KVSpace")


def verify(store, temporary, options):
    prepare_game(store)
    check_game(store)
    compile_functions(store, "surface/_triangulate")
    check_game(store)
    if options.window:
        check_window(store, options.expect_renderer)
    if options.x11_input:
        check_x11_input(store)
