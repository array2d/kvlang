import io
import re

from checks.graphics import image, prepare, render, save, shaders
from tutorial.support.commands import PROGRAM, command, compile_functions, layout
from tutorial.support.kvspace import read


def compile_shaders(store):
    command("bin/rwkernelglsl", "register", store)
    layout(store, "tutorial/3d/raster", "shader")
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def wrongtype(*float32 #red) -> (*[4]float32 #pixel) on gpu {
    *pixel = ndarray/_fill(*red, *red, *red, *red)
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
    compile_program = "bin/rwkernelglsl", "compile", store
    pair = "/lib/raster/vertex", "/lib/raster/fragment"
    command(*compile_program, *pair, "--write=/simple/")
    fields = "/simple/vertex", "/simple/fragment"
    material = read(store, *fields)
    for first, second, error in (("/lib/raster/corners", pair[1], b"on gpu"),
                                 (pair[0], "/lib/wrongtype", b"varying 1"),
                                 (pair[0], "/lib/overflow", b"32-bit range")):
        result = command(*compile_program, first, second, "--write=/simple/", failure=True)
        assert error in result.stderr, result.stderr
    assert read(store, *fields) == material
    for destination in ("/lib/", "/notagroup"):
        assert command(*compile_program, *pair, "--write=" + destination, failure=True).stderr
    print("PASS raster stage bindings, integer bounds and invalid destinations")


def prepare_geometry(store):
    command("bin/kvlanglayout", "/dev/stdin", store, source="""
def orders() -> (*bool #forward, *bool #reverse) {
    *forward = false
    *reverse = true
}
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
    graphics/roll(1.5707963267948966) -> (model)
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


def draw(store, expected, mode):
    triangle = render(store, "raster/triangle", "raster/color")
    depth = render(store, "raster/depth", "raster/color")
    reverse = render(store, "raster/depth", "raster/color", "reverse")
    renderer = triangle.stderr.decode().strip()
    assert renderer and expected in renderer, renderer
    assert triangle.stderr == depth.stderr == reverse.stderr
    compiled = command(PROGRAM, "call", store, "/lib/raster/shaded", "--read=/simple/")
    assert compiled.stdout == triangle.stdout and compiled.stderr == triangle.stderr
    assert depth.stdout == reverse.stdout, "Draw order changed depth visibility"
    result = triangle.stdout, depth.stdout
    triangle, overlap = (image(frame) for frame in result)
    assert triangle.size == (512, 512)
    assert triangle.getbbox() == (64, 65, 448, 384)
    assert triangle.getchannel("A").histogram()[255] == 61440
    center = triangle.getpixel((256, 256))
    assert all(abs(channel - expected) <= 1 for channel, expected in zip(center, (155, 137, 121, 255))), center
    assert overlap.size == (320, 240)
    assert overlap.getpixel((140, 120)) == (255, 64, 32, 255)
    assert overlap.getpixel((210, 120)) == (32, 159, 223, 255)
    command(PROGRAM, "call", store, "/lib/orders", "--write=/forward", "--write=/reverse")
    buffers = []
    for order in ("forward", "reverse"):
        command(PROGRAM, "call", store, "/lib/raster/overlap", "--read=/simple/", "--read=/" + order,
                "--write=/frame/color", "--write=/frame/depth", "--write=/frame/renderer")
        color, distances = read(store, "/frame/color", "/frame/depth")
        assert color == overlap.tobytes()
        assert len(distances) == 320 * 240 * 4
        assert set(memoryview(distances).cast("f")) == {0.5625, 0.84375, 1.0}
        buffers.append(distances)
    assert buffers[0] == buffers[1]
    print(f"PASS {renderer} ({mode}) projection, interpolation and draw order at all 76,800 pixels")
    return *result, buffers[0]


def resume(store, temporary, triangle):
    vertex, fragment = shaders("raster/color")
    paths = [temporary / shader.name for shader in (vertex, fragment)]
    paths[0].write_bytes(vertex.read_bytes())
    paths[1].write_bytes(fragment.read_bytes())
    command("bin/kvlanglayout", "/dev/stdin", store, source=f"""
def arrange() -> (*graphics/Camera/ #camera, *graphics/Material/ #material, *[3,6]float32 #mesh) {{
    *camera/ = {{}}
    *material/ = graphics/material("{paths[0]}", "{paths[1]}")
    *mesh = raster/corners()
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
    result = command(PROGRAM, "run", store, "/lib/raster/triangle", vertex, broken, failure=True)
    assert b"fragment shader" in result.stderr and not result.stdout, result.stderr
    incompatible = temporary / "incompatible.vert"
    source = vertex.read_text()
    for shader in (source.replace("location = 1", "location = 2"),
                   source.replace("vec3 pigment", "vec4 pigment").replace("= pigment;", "= pigment.rgb;")):
        incompatible.write_text(shader)
        result = command(PROGRAM, "run", store, "/lib/raster/triangle", incompatible, fragment, failure=True)
        assert b"[vertex input] pigment" in result.stderr and not result.stdout, result.stderr
    incompatible.write_text(source.replace("mat4 transform;", "mat4 transform[2];").replace("transform *", "transform[1] *"))
    result = command(PROGRAM, "run", store, "/lib/raster/triangle", incompatible, fragment, failure=True)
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


def verify(store, temporary, options):
    prepare(store)
    layout(store, "tutorial/3d/raster", "triangle", "depth")
    compile_shaders(store)
    prepare_geometry(store)
    check_geometry(store)
    if not options.layout_only:
        frames = draw(store, options.expect_renderer, "interpreter")
    compile_functions(store, "graphics/_perspective", "raster/_reverse", "surface/_triangulate")
    check_geometry(store)
    print("PASS exact grid boundaries, projection and model rotation")
    if options.layout_only:
        return
    assert frames == draw(store, options.expect_renderer, "v9"), "v9 changed the raster output"
    resume(store, temporary, frames[0])
    check_formats(store, temporary)
    save(options.output_directory, {"triangle.png": frames[0], "depth.png": frames[1], "depth.float32": frames[2]})
