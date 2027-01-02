import argparse
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from checks import animation, islands, raster, trefoil

SCENES = {"animation": animation, "islands": islands, "raster": raster, "trefoil": trefoil}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--scene", choices=SCENES)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--cuda", action="store_true")
    modes.add_argument("--layout-only", action="store_true")
    parser.add_argument("--window", action="store_true")
    parser.add_argument("--x11-input", action="store_true")
    parser.add_argument("--expect-renderer", default="")
    parser.add_argument("--output-directory", type=Path)
    options = parser.parse_args()
    scenes = [options.scene] if options.scene else list(SCENES)
    if options.cuda and "trefoil" not in scenes:
        parser.error("--cuda requires trefoil")
    if (options.window or options.x11_input) and (options.layout_only or "islands" not in scenes):
        parser.error("window tests require islands with a display")
    for name in scenes:
        with tempfile.TemporaryDirectory() as directory:
            SCENES[name].verify(f"shm://{directory}/{name}", Path(directory), options)


if __name__ == "__main__":
    main()
