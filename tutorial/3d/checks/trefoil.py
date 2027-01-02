import io
import tempfile

from checks.graphics import DIRECTORY, image, prepare, render, save
from tutorial.support.commands import PROGRAM, ROOT, command, compile_functions, layout
from tutorial.support.kvspace import read

COMPILER = ROOT / "bin/rwkernelglsl"
PUBLISHER = ROOT / "bin/rwkernelcuda"
GRID = "/lib/cuda/_surfacegrid"


def compile_shaders(store, temporary):
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def original() -> (*graphics/Material/ #material) {
    *material/ = graphics/material("tutorial/3d/trefoil/knot.vert", "tutorial/3d/trefoil/knot.frag")
}
def grayscale(*float32 #red) -> (*[4]float32 #pixel) on gpu {
    *pixel = ndarray/_fill(*red, *red, *red, *red)
}
def derivative(*[3]float32 #point, *[4,4]float32 #matrix) -> (*[4]float32 #clip, *float32 #tone) on gpu {
    coverage:float32 = trefoil/stripe((*point)[0], (*point)[1])
    vector:[4]float32 = ndarray/_fill((*point)[0], (*point)[1], (*point)[2], coverage)
    *clip = glsl/_transform(*matrix, vector)
    *tone = coverage
}
""")
    compile_program = COMPILER, "compile", store
    command(*compile_program, "/lib/trefoil/vertex", "/lib/trefoil/fragment", "--write=/generated/", cwd=temporary)
    fields = "/generated/vertex", "/generated/fragment"
    vertex, fragment = read(store, *fields)
    assert b"gl_Position" in vertex and b"for (" in vertex and b"fwidth(" in fragment
    assert b"fwidth(" not in vertex and b"gl_Position" not in fragment
    for first, second, error in (("trefoil/vertex", "grayscale", b"varyings"),
                                 ("derivative", "grayscale", b"fwidth")):
        result = command(*compile_program, "/lib/" + first, "/lib/" + second, "--write=/generated/", failure=True)
        assert error in result.stderr, result.stderr
    assert read(store, *fields) == (vertex, fragment)
    print("PASS trefoil varying counts and fragment-only derivatives")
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


def draw(store, expected, mode):
    result = render(store, "trefoil/knot", "trefoil/knot")
    renderer = result.stderr.decode().strip()
    assert renderer and expected in renderer, renderer
    knot = image(result.stdout)
    assert knot.size == (1024, 1024)
    assert 457300 < knot.getchannel("A").histogram()[255] < 457420
    assert knot.getpixel((125, 560))[0] > 220
    assert knot.getpixel((558, 130))[1] > 160
    assert knot.getpixel((730, 679))[3] == 0
    return result.stdout, compare_shaders(store, result.stdout, renderer, mode)


def cuda(store, knot):
    from tutorial.support.cuda import holder

    command(PUBLISHER, "publish", store, GRID, "--launch=192,1,1,128,1,1,0")
    with tempfile.TemporaryFile() as statistics:
        with holder(store, statistics):
            result = render(store, "trefoil/nvidia", "trefoil/knot")
            assert b"NVIDIA" in result.stderr and result.stdout == knot, result.stderr
            compiled = command(PROGRAM, "call", store, "/lib/trefoil/accelerated", "--read=/generated/")
            assert compiled.stdout == knot and compiled.stderr == result.stderr
        statistics.seek(0)
        report = statistics.read()
        assert b"allocations=4 released=4 " in report, report
    print("PASS CUDA and v9 produce identical frames on NVIDIA, four device allocations released")


def verify(store, temporary, options):
    prepare(store)
    command("bin/rwkernellayout", store, "nvcc", DIRECTORY / "trefoil/_surfacegrid.cu")
    command(PUBLISHER, "check", store, GRID)
    command(COMPILER, "register", store)
    layout(store, "tutorial/3d/trefoil", "render", "shader", "nvidia")
    vertex, fragment = compile_shaders(store, temporary)
    if not options.layout_only:
        frames = draw(store, options.expect_renderer, "interpreter")
    compile_functions(store, "graphics/_perspective", "surface/_triangulate")
    if options.layout_only:
        print("PASS trefoil GLSL, v9 and CUDA declaration")
        return
    assert frames == draw(store, options.expect_renderer, "v9"), "v9 changed the trefoil output"
    if options.cuda:
        cuda(store, frames[0])
    save(options.output_directory, {"knot.png": frames[0], "generated.png": frames[1],
                                     "generated.vert": vertex, "generated.frag": fragment})
