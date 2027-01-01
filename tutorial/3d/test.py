import argparse
import ctypes
import io
from pathlib import Path
import re
import subprocess
import sys
import tempfile

DIRECTORY = Path(__file__).resolve().parent
ROOT = DIRECTORY.parents[1]
sys.path.insert(0, str(ROOT))
COMPILER = ROOT / "bin/rwkernelglsl"
PROGRAM = ROOT / "bin/kvlang"
PUBLISHER = ROOT / "bin/rwkernelcuda"
GRID = "/lib/cuda/_surfacegrid"


def command(*arguments, source="", failure=False, cwd=ROOT):
    result = subprocess.run(arguments, cwd=cwd, input=source.encode(), capture_output=True, timeout=90)
    if (result.returncode != 0) != failure or result.returncode < 0:
        raise AssertionError((arguments, result.returncode, result.stderr.decode(errors="replace")))
    return result


def prepare(store):
    register = ROOT / "bin/rwkernellayout"
    command(register, store, "clang", *sorted((ROOT / "rwkernel").rglob("_*.c")))
    command(register, store, "nvcc", DIRECTORY / "_surfacegrid.cu")
    command(PUBLISHER, "check", store, GRID)
    command(COMPILER, "register", store)
    for name in ("print", "string", "graphics"):
        command("bin/kvlanglayout", f"stdlib/{name}.kv", store)
    for source in sorted(DIRECTORY.glob("*.kv")):
        command("bin/kvlanglayout", source, store)


def compile_functions(store):
    result = command("bin/v9", "compile", store, "/lib/", "--rwfunc-only")
    for name in ("graphics/_perspective", "scene/_reverse", "surface/_grid"):
        assert f"/lib/{name}/cpu/".encode() in result.stdout, (name, result.stderr)


def read(store, *paths):
    from tutorial.cuda.test import space, address_of, header_size, length, text_strict

    connection = space.kvspaceConnect(store.encode())
    assert connection
    try:
        result = []
        for path in paths:
            key = path.encode()
            address = address_of(connection, key, len(key), None, text_strict)
            result.append(ctypes.string_at(address + header_size, length.from_address(address).value))
        return tuple(result)
    finally:
        space.kvspaceClose(connection)


def compile_shaders(store, temporary):
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def original() -> (*graphics/Material/ #material) {
    *material/ = graphics/material("tutorial/3d/knot.vert", "tutorial/3d/knot.frag")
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
    command(*call, "/lib/surface/parameters", "--write=/parameters")
    command(*call, "/lib/surface/grid", "--read=/parameters", "--write=/vertices")
    depths = []
    for material in ("original", "generated"):
        command(*call, "/lib/surface/draw", f"--read=/{material}/", "--read=/vertices",
                "--write=/frame/color", "--write=/frame/depth", "--write=/frame/renderer")
        color, depth, device = read(store, "/frame/color", "/frame/depth", "/frame/renderer")
        assert device.decode("utf-32-le") == renderer
        assert len(depth) == len(color) == 1024 * 1024 * 4
        assert color == Image.open(io.BytesIO(knot)).tobytes()
        depths.append(depth)
    assert depths[0] == depths[1], "GLSL translation changed the depth buffer"
    assert 0 < min(memoryview(depths[1]).cast("f")) < 1
    with tempfile.TemporaryDirectory() as empty:
        generated = command(*call, "/lib/surface/shaded", "--read=/generated/", cwd=empty)
    assert generated.stdout == knot and generated.stderr.decode().strip() == renderer
    print(f"PASS {renderer} ({mode}) handwritten and generated GLSL match all 1,048,576 RGBA and depth values")
    return generated.stdout


def shaders(name):
    return DIRECTORY / f"{name}.vert", DIRECTORY / f"{name}.frag"


def render(store, name, *arguments):
    material = "knot" if name.startswith("surface/") else "color"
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
    knot = render(store, "surface/knot")
    renderer = triangle.stderr.decode().strip()
    assert renderer and expected in renderer, renderer
    assert all(result.stderr == triangle.stderr for result in (depth, reverse, knot))
    assert depth.stdout == reverse.stdout, "Draw order changed depth visibility"
    frames = triangle.stdout, depth.stdout, knot.stdout
    inspect(frames)
    print(f"PASS {renderer} ({mode}) projection, color interpolation, depth order and shaded surface")
    return (*frames, compare_shaders(store, knot.stdout, renderer, mode))


def resume(store, temporary, triangle):
    vertex, fragment = shaders("color")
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

    vertex, fragment = shaders("color")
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
    from tutorial.cuda.test import holder

    command(PUBLISHER, "publish", store, GRID, "--launch=192,1,1,128,1,1,0")
    with tempfile.TemporaryFile() as statistics:
        with holder(store, statistics):
            result = render(store, "surface/nvidia")
            assert b"NVIDIA" in result.stderr and result.stdout == knot, result.stderr
            compiled = command(PROGRAM, "call", store, "/lib/surface/accelerated", "--read=/generated/")
            assert compiled.stdout == knot and compiled.stderr == result.stderr
        statistics.seek(0)
        report = statistics.read()
        assert b"allocations=4 released=4 " in report, report
    print("PASS CUDA and v9 produce identical frames on NVIDIA, four device allocations released")


def main():
    parser = argparse.ArgumentParser()
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--cuda", action="store_true")
    modes.add_argument("--layout-only", action="store_true")
    parser.add_argument("--expect-renderer", default="")
    parser.add_argument("--output-directory", type=Path)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        temporary = Path(directory)
        store = f"shm://{temporary}/library"
        prepare(store)
        sources = compile_shaders(store, temporary)
        if options.layout_only:
            compile_functions(store)
            print("PASS 3D layout, GLSL and v9 compilation and CUDA declaration")
            return
        frames = draw(store, options.expect_renderer, "interpreter")
        compile_functions(store)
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
