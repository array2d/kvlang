import argparse
import errno
import io
import os
from pathlib import Path
import re
import select
import struct
import subprocess
import sys
import tempfile
import wave

DIRECTORY = Path(__file__).resolve().parent
ROOT = DIRECTORY.parents[1]
sys.path.insert(0, str(ROOT))
from tutorial.support.kvspace import read

COMPILER = ROOT / "bin/rwkernelglsl"
PROGRAM = ROOT / "bin/kvlang"
PUBLISHER = ROOT / "bin/rwkernelcuda"
GRID = "/lib/cuda/_surfacegrid"


def command(*arguments, source="", failure=False, cwd=ROOT, environment=None):
    result = subprocess.run(arguments, cwd=cwd, input=source.encode(), capture_output=True, timeout=90, env=environment)
    if (result.returncode != 0) != failure or result.returncode < 0:
        raise AssertionError((arguments, result.returncode, result.stderr.decode(errors="replace")))
    return result


def prepare(store):
    register = ROOT / "bin/rwkernellayout"
    command(register, store, "clang", *sorted((ROOT / "rwkernel").rglob("_*.c")))
    command(register, store, "nvcc", DIRECTORY / "trefoil/_surfacegrid.cu")
    command(PUBLISHER, "check", store, GRID)
    command(COMPILER, "register", store)
    for name in ("print", "string", "math", "networld/binary", "animation/skeleton", "animation/trajectory"):
        command("bin/kvlanglayout", f"stdlib/{name}.kv", store)
    for source in sorted((ROOT / "stdlib/graphics").glob("*.kv")):
        command("bin/kvlanglayout", source, store)
    for source in ("raster/triangle", "raster/depth", "trefoil/render", "trefoil/shader", "trefoil/nvidia", "animation/skeleton", "animation/trajectory"):
        command("bin/kvlanglayout", DIRECTORY / f"{source}.kv", store)


def compile_functions(store):
    result = command("bin/v9", "compile", store, "/lib/", "--rwfunc-only")
    for name in ("graphics/_perspective", "scene/_reverse", "surface/_triangulate", "skeleton/_forward"):
        assert f"/lib/{name}/cpu/".encode() in result.stdout, (name, result.stderr)


def prepare_geometry(store):
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def smallgrid() -> () {
    dimensions:[3]float32 = [2.0, 4.0, 0.125]
    vertices:[48,3]float32 = surface/grid(dimensions)
    _assert(vertices[0,0] == 0.0 && vertices[0,1] == 0.0)
    _assert(vertices[2,0] == 0.5 && vertices[2,1] == 0.25)
    _assert(vertices[46,0] == 1.0 && vertices[46,1] == 1.0 && vertices[46,2] == 0.125)
    camera:[4,4]float64 = graphics/orbit(1.0, 2.0, 3.0, 0.0, 0.0, 2.0, 2.0, 2.0, 1.0, 3.0)
    _assert(camera[0,0] == 1.0 && camera[0,3] == -1.0 && camera[1,3] == -4.0)
    _assert(camera[2,2] == -2.0 && camera[2,3] == 7.0 && camera[3,3] == 5.0)
    model:[4,4]float64 = graphics/placement(4.0, 5.0, 6.0, 0.0, 2.0)
    _assert(model[0,0] == 2.0 && model[0,3] == 4.0 && model[1,3] == 5.0 && model[2,3] == 6.0)
}
def quotientgrid() -> () {
    dimensions:[3]float32 = [10.0, 7.0, 0.25]
    vertices:[420,3]float32 = surface/grid(dimensions)
    _assert(vertices[416,0] == 1.0 && vertices[416,1] == 1.0)
    _assert(vertices[216,0] == 0.5 && vertices[216,0] == vertices[175,0])
    _assert(vertices[216,1] == vertices[215,1] && vertices[216,2] == 0.25)
}
def rolledmodel() -> () {
    model:[4,4]float64 = graphics/placement(1.0, 2.0, 3.0, 0.0, 2.0)
    model = graphics/roll(1.5707963267948966)
    _assert(model[0,1] == -2.0 && model[1,0] == 2.0 && model[2,2] == 2.0)
    _assert(model[0,3] == 1.0 && model[1,3] == 2.0 && model[2,3] == 3.0)
}
def fractionalgrid() -> () {
    dimensions:[3]float32 = [2.0, 1.5, 0.125]
    vertices:[12,3]float32 = surface/grid(dimensions)
}
def emptygrid() -> () {
    dimensions:[3]float32 = [0.0, 2.0, 0.125]
    vertices:[12,3]float32 = surface/grid(dimensions)
}
def invalidlens() -> () {
    matrix:[4,4]float64 = graphics/orbit(0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 2.0, 2.0)
}
""")


def check_geometry(store):
    for entry in ("smallgrid", "quotientgrid", "rolledmodel"):
        command(PROGRAM, "run", store, "/lib/" + entry)
    for entry in ("fractionalgrid", "emptygrid", "invalidlens"):
        failure = command(PROGRAM, "run", store, "/lib/" + entry, failure=True)
        assert b"assert" in failure.stderr.lower(), failure.stderr


def compile_shaders(store, temporary):
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def original() -> (*graphics/Material/ #material) {
    *material/ = graphics/material("tutorial/3d/trefoil/knot.vert", "tutorial/3d/trefoil/knot.frag")
}
def projected(*[3]float32 #point, *[3]float32 #tint, *[4,4]float32 #matrix) -> (
    *[4]float32 #coordinate, *[3]float32 #paint
) on gpu {
    one:float32 = 1.0
    vector:[4]float32 = ndarray/_fill((*point)[0], (*point)[1], (*point)[2], one)
    *coordinate = glsl/_transform(*matrix, vector)
    *paint = *tint
}
def painted(*[3]float32 #color) -> (*[4]float32 #pixel) on gpu {
    opacity:float32 = 1.0
    *pixel = ndarray/_fill((*color)[0], (*color)[1], (*color)[2], opacity)
}
def mismatch(*float32 #red) -> (*[4]float32 #pixel) on gpu {
    *pixel = ndarray/_fill(*red, *red, *red, *red)
}
def derivative(*[3]float32 #point, *[4,4]float32 #matrix) -> (*[4]float32 #clip, *[3]float32 #tone) on gpu {
    coverage:float32 = trefoil/stripe((*point)[0], (*point)[1])
    vector:[4]float32 = ndarray/_fill((*point)[0], (*point)[1], (*point)[2], coverage)
    *clip = glsl/_transform(*matrix, vector)
    *tone = *point
}
def overflow(*[3]float32 #color) -> (*[4]float32 #pixel) on gpu {
    alpha:float32 = 1.0
    index:int64 = 0
    while (index < 2147483648) {
        alpha = alpha + glsl/_float32(index)
        index = index + 1
    }
    *pixel = ndarray/_fill((*color)[0], (*color)[1], (*color)[2], alpha)
}
""")
    compile_program = COMPILER, "compile", store
    command(*compile_program, "/lib/projected", "/lib/painted", "--write=/simple/")
    command(*compile_program, "/lib/trefoil/vertex", "/lib/trefoil/fragment", "--write=/generated/", cwd=temporary)
    fields = "/generated/vertex", "/generated/fragment"
    vertex, fragment = read(store, *fields)
    assert b"gl_Position" in vertex and b"for (" in vertex and b"fwidth(" in fragment
    assert b"fwidth(" not in vertex and b"gl_Position" not in fragment
    for first, second, error in (("scene/corners", "painted", b"on gpu"),
                                 ("projected", "mismatch", b"varying 1"),
                                 ("projected", "trefoil/fragment", b"varyings"),
                                 ("derivative", "painted", b"fwidth"),
                                 ("projected", "overflow", b"32-bit range")):
        result = command(*compile_program, "/lib/" + first, "/lib/" + second, "--write=/generated/", failure=True)
        assert error in result.stderr, result.stderr
    assert read(store, *fields) == (vertex, fragment)
    assert command(*compile_program, "/lib/projected", "/lib/painted", "--write=/lib/", failure=True).stderr
    assert command(*compile_program, "/lib/projected", "/lib/painted", "--write=/notagroup", failure=True).stderr
    print("PASS GLSL stage bindings, integer bounds, fragment-only derivatives and rejected programs")
    return vertex, fragment


def compare_shaders(store, knot, renderer, mode):
    from PIL import Image

    call = PROGRAM, "call", store
    command(*call, "/lib/original", "--write=/original/")
    command(*call, "/lib/trefoil/mesh", "--write=/vertices")
    depths = []
    for material in ("original", "generated"):
        command(*call, "/lib/trefoil/draw", f"--read=/{material}/", "--read=/vertices",
                "--write=/frame/color", "--write=/frame/depth", "--write=/frame/renderer")
        color, depth, device = read(store, "/frame/color", "/frame/depth", "/frame/renderer")
        assert device.decode("utf-32-le") == renderer
        assert len(depth) == len(color) == 1024 * 1024 * 4
        assert color == Image.open(io.BytesIO(knot)).tobytes()
        depths.append(depth)
    assert depths[0] == depths[1], "GLSL translation changed the depth buffer"
    assert 0 < min(memoryview(depths[1]).cast("f")) < 1
    with tempfile.TemporaryDirectory() as empty:
        generated = command(*call, "/lib/trefoil/shaded", "--read=/generated/", cwd=empty)
    assert generated.stdout == knot and generated.stderr.decode().strip() == renderer
    print(f"PASS {renderer} ({mode}) handwritten and generated GLSL match all 1,048,576 RGBA and depth values")
    return generated.stdout


def shaders(name):
    return DIRECTORY / f"{name}.vert", DIRECTORY / f"{name}.frag"


def render(store, name, *arguments):
    material = "trefoil/knot" if name.startswith("trefoil/") else "raster/color"
    return command(PROGRAM, "run", store, "/lib/" + name, *shaders(material), *arguments)


def inspect(frames):
    from PIL import Image

    triangle, overlap, knot = [Image.open(io.BytesIO(frame)) for frame in frames]
    for image in (triangle, overlap, knot):
        assert image.format == "PNG" and image.mode == "RGBA"
        assert image.getpixel((0, 0)) == (0, 0, 0, 0)
    assert triangle.size == (512, 512)
    assert triangle.getbbox() == (64, 65, 448, 384)
    assert triangle.getchannel("A").histogram()[255] == 61440
    center = triangle.getpixel((256, 256))
    assert all(abs(channel - expected) <= 1 for channel, expected in zip(center, (155, 137, 121, 255))), center
    assert overlap.size == (320, 240)
    assert overlap.getpixel((140, 120)) == (255, 64, 32, 255)
    assert overlap.getpixel((210, 120)) == (32, 159, 223, 255)
    assert knot.size == (1024, 1024)
    assert 457300 < knot.getchannel("A").histogram()[255] < 457420
    assert knot.getpixel((125, 560))[0] > 220
    assert knot.getpixel((558, 130))[1] > 160
    assert knot.getpixel((730, 679))[3] == 0


def draw(store, expected, mode):
    triangle = render(store, "scene/triangle")
    depth = render(store, "scene/depth")
    reverse = render(store, "scene/depth", "reverse")
    knot = render(store, "trefoil/knot")
    renderer = triangle.stderr.decode().strip()
    assert renderer and expected in renderer, renderer
    assert all(result.stderr == triangle.stderr for result in (depth, reverse, knot))
    assert depth.stdout == reverse.stdout, "Draw order changed depth visibility"
    frames = triangle.stdout, depth.stdout, knot.stdout
    inspect(frames)
    print(f"PASS {renderer} ({mode}) projection, color interpolation, depth order and shaded surface")
    return (*frames, compare_shaders(store, knot.stdout, renderer, mode))


def resume(store, temporary, triangle):
    vertex, fragment = shaders("raster/color")
    paths = [temporary / shader.name for shader in (vertex, fragment)]
    paths[0].write_bytes(vertex.read_bytes())
    paths[1].write_bytes(fragment.read_bytes())
    command("bin/kvlanglayout", "/dev/stdin", store, source=f"""
def arrange() -> (*graphics/Camera/ #camera, *graphics/Material/ #material, *[3,6]float32 #mesh) {{
    *camera/ = {{}}
    *material/ = graphics/material("{paths[0]}", "{paths[1]}")
    *mesh = scene/corners()
}}
def check(*[+]uint8 #color, *[+]float32 #depth) -> () {{
    _assert(_float64((*depth)[256,256]) == 0.5625)
    print(image/_encodepng(*color))
}}
def coloronly(*graphics/Camera/ #camera, *graphics/Material/ #material, *[3,6]float32 #mesh) -> () {{
    matrix:[4,4]float32 = graphics/projection(*camera/)
    (image:[512,512,4]uint8, _, _) = opengl/_drawtriangles(
        512, 512, *mesh, matrix, (*material)/vertex, (*material)/fragment
    )
    print(image/_encodepng(image))
}}
""")
    call = PROGRAM, "call", store
    command(*call, "/lib/arrange", "--write=/camera/", "--write=/material/", "--write=/mesh")
    for path in paths:
        path.unlink()
    scene = "--read=/camera/", "--read=/material/", "--read=/mesh"
    paused = command(*call, "/lib/graphics/draw", "--pauseafterinstructions=1", *scene,
                     "--write=/frame/color", "--write=/frame/depth", "--write=/renderer")
    identifier = re.fullmatch(rb"paused vid=(\d+)\s*", paused.stderr)
    assert identifier and not paused.stdout, paused.stderr
    command(PROGRAM, "resume", store, identifier[1])
    result = command(*call, "/lib/check", "--read=/frame/color", "--read=/frame/depth")
    assert result.stdout == triangle
    assert command(*call, "/lib/coloronly", *scene).stdout == triangle
    assert command(*call, "/lib/coloronly", "--read=/camera/", "--read=/simple/", "--read=/mesh").stdout == triangle
    print("PASS resume from KVSpace camera, vertices and shader sources in a new process")


def check_formats(store, temporary):
    from PIL import Image

    vertex, fragment = shaders("raster/color")
    broken = temporary / "invalid.frag"
    broken.write_text("#version 330 core\nvoid main() { invalid }")
    result = command(PROGRAM, "run", store, "/lib/scene/triangle", vertex, broken, failure=True)
    assert b"fragment shader" in result.stderr and not result.stdout, result.stderr
    incompatible = temporary / "incompatible.vert"
    source = vertex.read_text()
    for shader in (source.replace("location = 1", "location = 2"),
                   source.replace("vec3 pigment", "vec4 pigment").replace("= pigment;", "= pigment.rgb;")):
        incompatible.write_text(shader)
        result = command(PROGRAM, "run", store, "/lib/scene/triangle", incompatible, fragment, failure=True)
        assert b"[vertex input] pigment" in result.stderr and not result.stdout, result.stderr
    incompatible.write_text(source.replace("mat4 transform;", "mat4 transform[2];").replace("transform *", "transform[1] *"))
    result = command(PROGRAM, "run", store, "/lib/scene/triangle", incompatible, fragment, failure=True)
    assert b"uniform mat4 transform" in result.stderr and not result.stdout, result.stderr
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def incomplete() -> () {
    camera/:graphics/Camera/ = {}
    vertices:[2,3]float32 = [0.0...]
    matrix:[4,4]float32 = graphics/projection(camera/)
    source:[]uint8 = [0]
    (image:[+]uint8, _, _) = opengl/_drawtriangles(32, 24, vertices, matrix, source, source)
    print(image/_encodepng(image))
}
def rgb() -> () {
    pixels:[1,2,3]uint8 = [240,0,80, 0,155,243]
    print(image/_encodepng(pixels))
}
def flat() -> () {
    pixels:[2,3]uint8 = [240,0,80, 0,155,243]
    print(image/_encodepng(pixels))
}
""")
    result = command(PROGRAM, "run", store, "/lib/incomplete", failure=True)
    assert b"[3N,3K]float32" in result.stderr and not result.stdout, result.stderr
    image = Image.open(io.BytesIO(command(PROGRAM, "run", store, "/lib/rgb").stdout))
    assert image.mode == "RGB" and image.size == (2, 1) and image.tobytes() == bytes((240, 0, 80, 0, 155, 243))
    assert not command(PROGRAM, "run", store, "/lib/flat", failure=True).stdout
    print("PASS RGB byte order, invalid pixel shapes, incomplete triangles and incompatible shaders")


def cuda(store, knot):
    from tutorial.support.cuda import holder

    command(PUBLISHER, "publish", store, GRID, "--launch=192,1,1,128,1,1,0")
    with tempfile.TemporaryFile() as statistics:
        with holder(store, statistics):
            result = render(store, "trefoil/nvidia")
            assert b"NVIDIA" in result.stderr and result.stdout == knot, result.stderr
            compiled = command(PROGRAM, "call", store, "/lib/trefoil/accelerated", "--read=/generated/")
            assert compiled.stdout == knot and compiled.stderr == result.stderr
        statistics.seek(0)
        report = statistics.read()
        assert b"allocations=4 released=4 " in report, report
    print("PASS CUDA and v9 produce identical frames on NVIDIA, four device allocations released")


def prepare_game(store):
    for name in ("device/keyboard", "device/mouse", "device/window"):
        command("bin/kvlanglayout", f"stdlib/{name}.kv", store)
    for name in ("lighting", "assets", "controls", "draw", "play"):
        command("bin/kvlanglayout", DIRECTORY / "islands" / f"{name}.kv", store)
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def selectmotion() -> () {
    scene/:islands/Scene/ = {
        idle/={mesh=1 samples=7 frequency=4.0}
        running/={mesh=2 samples=5 frequency=6.0}
        jumping/={mesh=3 samples=1 frequency=2.0}
        cheering/={mesh=4 samples=3 frequency=8.0}
    }
    player/:islands/Player/ = {time=2.25 angle=1.0 heading=2.0}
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
    player/ = islands/advance(0.02, 0.0, 1.0, true)
    count:int64 = 0
    while (count < 50) {
        player/ = islands/advance(0.02, 0.0, 1.0, false)
        count = count + 1
    }
    _assert(player/y == 0.0 && player/z < -31.0)
    player/ = {x=2.0, z=-28.5, score=2}
    count = 0
    while (count < 16) {
        player/ = islands/advance(0.05, 0.0, 0.0, false)
        count = count + 1
    }
    _assert(player/x == 5.0 && player/z == -16.0 && player/score == 2)
    player/ = {x=-1.0, z=-40.0, score=2}
    player/ = islands/advance(0.02, 0.0, 1.0, false)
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
    /device/ = device/_closewindow()
}

def badkey() -> (/device/) {
    /device/ = window/open("KVLang invalid input", 480, 270)
    down:bool = keyboard/down(/device/, "not a scancode")
}

def show() -> (/device/) {
    /device/ = window/open("Knot Isles test", 640, 360)
    scene/:islands/Scene/ = islands/load(/device/)
    player/:islands/Player/ = {}
    count:int64 = 0
    while (count < 6) {
        (/device/, frame/:window/Frame/) = window/poll()
        _assert(frame/open && frame/width == 640 && frame/height == 360 && frame/seconds >= 0.0)
        player/ = islands/update(/device/, frame/seconds)
        islands/draw(/device/, scene/, player/, 1.77777777778)
        count = count + 1
    }
    println(vthread/_vid())
    /device/ = window/close()
}
""")


def check_skeleton(store):
    command(PROGRAM, "run", store, "/lib/dance/record")
    command(PROGRAM, "call", store, "/lib/dance/perform", "--write=/dancer/", "--write=/automaton/")
    paths = [f"/{name}/{key}" for name in ("dancer", "automaton") for key in ("coordinates", "rotations")]
    poses = read(store, *paths)
    turn = 0.5 ** 0.5
    rotation = (0.0, 0.0, turn, turn)
    expected = (
        (0.25, 0, 1, 0.25, 1, 1, 0.25, 1.5, 1),
        rotation * 3,
        (0.5, 0, 2, 0.5, 0, 2.3, 0.5, 1.5, 2, 0.5, 2.3, 2),
        rotation * 2 + (-turn, turn, 0.0, 0.0) + rotation,
    )
    for path, data, reference in zip(paths, poses, expected):
        actual = struct.unpack(f"{len(reference)}d", data)
        assert all(abs(a - b) < 1e-12 for a, b in zip(actual, reference)), (path, actual)
    printout = command(PROGRAM, "run", store, "/lib/dance/compare").stdout
    assert printout == b"dancer 0.25 1.50 1.00\nautomaton 0.50 2.30 2.00\n", printout
    positions = command(PROGRAM, "run", store, "/lib/keyframes/run").stdout
    samples = [tuple(map(float, line.split())) for line in positions.splitlines()]
    assert samples == [(1, 1, 0, 0), (61 / 60, 1, 2, 0), (2, 2, 2, 0), (0, 0, 0, 0)], samples
    return poses


def check_motion_contract(store):
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def seek([2,3,4]float64 /movement/turn) -> () {
    character/:skeleton/Topology/ = dance/dancer()
    finish/:skeleton/Pose/ = dance/turn(character/, 1.5, /movement/turn)
    start/:skeleton/Pose/ = dance/turn(character/, 0.0, /movement/turn)
    _assert(finish/coordinates[6] == -1.0 && start/coordinates[6] == 1.5)
}
def expired([2,3,4]float64 /movement/turn) -> () {
    character/:skeleton/Topology/ = dance/dancer()
    past/:skeleton/Pose/ = dance/turn(character/, 2.0, /movement/turn)
}
def reversedtime() -> () {
    keys:[4,4]float64 = [0.0, 0.0, 0.0, 0.0, 2.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 3.0, 0.0, 0.0, 0.0]
    animation/validatepath(keys)
}
def triplecut() -> () {
    keys:[4,4]float64 = [0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0]
    animation/validatepath(keys)
}
def cyclic() -> () {
    parents:[]int64 = [-1, 1]
    offsets:[]float64 = [0.0, 0.0, 1.0, 0.0, 0.0, 1.0]
    rotations:[]float64 = [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0]
    joints:[]int64 = [0, 1]
    invalid/:skeleton/Topology/ = skeleton/bind(parents, offsets, rotations, joints)
}
""")
    command(PROGRAM, "run", store, "/lib/seek")
    for name in ("expired", "cyclic", "reversedtime", "triplecut"):
        result = command(PROGRAM, "run", store, f"/lib/{name}", failure=True)
        assert b"assert" in result.stderr, result.stderr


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


def check_music(store, temporary):
    command("bin/kvlanglayout", "stdlib/device/music.kv", store)
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def loadpulse() -> (*[]uint8 #wave) {
    *wave = networld/fs/_read("pulse.wav", 0, networld/fs/_size("pulse.wav"))
}
def samplemusic() -> (/device/) {
    (/device/, active:bool) = music/playing()
    println(vthread/_vid(), active)
    (line:[]char/utf32, more:bool) = stdio/_readline()
    _assert(more)
}
def musiccontrols(*[]uint8 #wave) -> (/device/) {
    /device/ = music/play(*wave)
    /device/ = samplemusic()
    /device/ = music/pause()
    /device/ = samplemusic()
    /device/ = music/resume()
    /device/ = samplemusic()
    /device/ = music/stop()
    /device/ = samplemusic()
    /device/ = music/play(*wave)
    /device/ = music/play(*wave)
}
def finishmusic(*[]uint8 #wave) -> (/device/) {
    /device/ = music/play(*wave)
    while (true) {
        (/device/, active:bool) = music/playing()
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
    path.unlink()
    environment = dict(os.environ, SDL_AUDIODRIVER="dummy", SDL_AUDIO_DRIVER="dummy",
                       SDL_VIDEODRIVER="disabled", SDL_VIDEO_DRIVER="disabled")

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
    suspended = command(*play, "--pauseafterinstructions=1", environment=environment, failure=True)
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


def check_window(store, expected_renderer):
    run = PROGRAM, "run", store
    paused = command(*run, "--pauseafterinstructions=1", "/lib/parked", failure=True)
    assert b"[active-window]" in paused.stderr, paused.stderr
    invalid = command(*run, "/lib/badkey", failure=True)
    assert b"/lib/keyboard/down/" in invalid.stderr, invalid.stderr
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
        (/device/, frame/:window/Frame/) = window/poll()
        (x:float64, y:float64) = mouse/wheel(/device/)
        println(keyboard/down(/device/, "W"), keyboard/pressed(/device/, "W"), keyboard/released(/device/, "W"),
                mouse/down(/device/, "left"), mouse/pressed(/device/, "left"), mouse/released(/device/, "left"), y > 0.0)
    }
    /device/ = window/close()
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


def main():
    parser = argparse.ArgumentParser()
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--cuda", action="store_true")
    modes.add_argument("--layout-only", action="store_true")
    parser.add_argument("--window", action="store_true")
    parser.add_argument("--x11-input", action="store_true")
    parser.add_argument("--expect-renderer", default="")
    parser.add_argument("--output-directory", type=Path)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        temporary = Path(directory)
        store = f"shm://{temporary}/library"
        prepare(store)
        prepare_geometry(store)
        sources = compile_shaders(store, temporary)
        check_geometry(store)
        prepare_game(store)
        check_music(store, temporary)
        check_game(store)
        poses = check_skeleton(store)
        check_motion_contract(store)
        if options.layout_only:
            compile_functions(store)
            check_geometry(store)
            assert poses == check_skeleton(store)
            check_game(store)
            print("PASS 3D layout, GLSL and v9 compilation and CUDA declaration")
            return
        frames = draw(store, options.expect_renderer, "interpreter")
        compile_functions(store)
        check_geometry(store)
        assert poses == check_skeleton(store)
        print("PASS independent skeleton topologies, joint mapping, reverse seek and v9 parity")
        check_game(store)
        if options.window:
            check_window(store, options.expect_renderer)
        if options.x11_input:
            check_x11_input(store)
        assert frames == draw(store, options.expect_renderer, "v9"), "v9 changed the rendered frames"
        resume(store, temporary, frames[0])
        check_formats(store, temporary)
        if options.cuda:
            cuda(store, frames[2])
        if options.output_directory:
            options.output_directory.mkdir(parents=True, exist_ok=True)
            for name, frame in zip(("triangle", "depth", "knot", "generated"), frames):
                (options.output_directory / f"{name}.png").write_bytes(frame)
            for stage, source in zip(("vert", "frag"), sources):
                (options.output_directory / f"generated.{stage}").write_bytes(source)


if __name__ == "__main__":
    main()
