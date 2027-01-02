import io
from pathlib import Path

from tutorial.support.commands import ROOT, command, layout, register

DIRECTORY = Path(__file__).resolve().parents[1]


def prepare(store):
    register(store, "string/manipulation", "math", "networld/binary")
    for source in sorted((ROOT / "stdlib/graphics").glob("*.kv")):
        command("bin/kvlanglayout", source, store)


def window(store):
    layout(store, "stdlib/device", "keyboard", "mouse", "window")
    layout(store, "stdlib/graphics/window", "mesh", "orbit")


def shaders(name):
    return DIRECTORY / f"{name}.vert", DIRECTORY / f"{name}.frag"


def render(store, name, material, *arguments):
    return command("bin/kvlang", "run", store, "/lib/" + name, *shaders(material), *arguments)


def image(data):
    from PIL import Image

    frame = Image.open(io.BytesIO(data))
    assert frame.format == "PNG" and frame.mode == "RGBA"
    assert frame.getpixel((0, 0)) == (0, 0, 0, 0)
    return frame


def save(folder, artifacts):
    if folder:
        folder.mkdir(parents=True, exist_ok=True)
        for name, contents in artifacts.items():
            (folder / name).write_bytes(contents)
