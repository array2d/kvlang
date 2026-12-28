import argparse
import ctypes
from contextlib import contextmanager
import itertools
import os
from pathlib import Path
import re
import select
import struct
import subprocess
import sys
import tempfile
import time

directory = Path(__file__).resolve().parent
project = directory.parents[1]
sys.path.insert(0, str(project))
from tutorial.test import _compare_lines, parse_expects

extension = "dylib" if sys.platform == "darwin" else "so"
layout = project / "bin/kvlanglayout"
runner = project / "bin/kvlang"
space = ctypes.CDLL(str(project / f"lib/libkvspace.{extension}"))
pointer = ctypes.c_void_p
length = ctypes.c_uint64
path_arguments = (pointer, ctypes.c_char_p, length, pointer, ctypes.c_int)
space.kvspaceConnect.argtypes = [ctypes.c_char_p]
space.kvspaceConnect.restype = pointer
space.kvspaceClose.argtypes = [pointer]
space.kvspaceClose.restype = None
space.kvspaceXvalueInProcessAddress.argtypes = [pointer]
space.kvspaceXvalueInProcessAddress.restype = pointer
space.kvspaceAnchorOf.argtypes = (*path_arguments, pointer)
space.kvspaceMakeIndex.argtypes = path_arguments
space.kvspaceResolveOffset.argtypes = (*path_arguments, ctypes.POINTER(length))
space.kvspaceRealloc.argtypes = (*path_arguments, length, length, ctypes.POINTER(length))

text_strict = 4
header_size = 16
language_type, architecture, signature, dependencies, publication = 1, 3, 4, 5, 9
scalar_types = {b"int64": 1, b"bool": 2, b"float64": 4}
read_array, write_array, inplace_array = 229, 227, 32
array_parameters = {(-1, 0): read_array, (1, 0): write_array, (1, 2): inplace_array}


class Anchor(ctypes.Structure):
    _fields_ = [("node_offset", length), ("epoch", length), ("depth", length), ("flags", ctypes.c_uint32)]


class Target(ctypes.Structure):
    _fields_ = [("architecture", ctypes.c_char_p), ("path", ctypes.c_char_p), ("implementation", ctypes.c_char_p)]


def check(status, key):
    if status:
        raise OSError(-status, os.strerror(-status), key)


def cuda_target():
    runtime = ctypes.CDLL(str(project / f"lib/libruntimec3.{extension}"))
    if not hasattr(runtime, "rwkernel_cuda_target"):
        raise SystemExit("Build runtimec3 with KVLANG_CUDA=ON")
    runtime.rwkernel_cuda_target.restype = ctypes.POINTER(Target)
    target = runtime.rwkernel_cuda_target()
    if not target:
        raise SystemExit("runtimec3 found no supported CUDA device")
    return target.contents


class Definition:
    def __init__(self, handle, name):
        self.handle = handle
        self.anchor = ctypes.pointer(Anchor())
        self.name = name
        key = f"/lib/{name}/".encode()
        check(space.kvspaceAnchorOf(handle, key, len(key), None, text_strict, self.anchor), key)

    def path(self, key):
        return self.handle, key, len(key), self.anchor, text_strict

    def read(self, key):
        offset = length()
        check(space.kvspaceResolveOffset(*self.path(key), ctypes.byref(offset)), key)
        address = space.kvspaceXvalueInProcessAddress(self.handle) + offset.value
        return ctypes.string_at(address + header_size, length.from_address(address).value)

    def write(self, key, body, datatype, metadata=()):
        attributes = [(language_type, datatype), *metadata]
        encoded = b"".join(struct.pack("<BH", tag, len(value)) + value for tag, value in attributes)
        offset = length()
        check(space.kvspaceRealloc(*self.path(key), len(body), len(encoded), ctypes.byref(offset)), key)
        address = space.kvspaceXvalueInProcessAddress(self.handle) + offset.value + header_size
        ctypes.memmove(address, body + encoded, len(body) + len(encoded))

    def parameters(self, direction):
        types = bytearray()
        for column in itertools.count(direction, direction):
            try:
                declaration = self.read(f".param/@[2]int32:0,{column}".encode())
            except FileNotFoundError:
                return bytes(types)
            flags = declaration[0]
            datatype = declaration[1:declaration.index(0, 1)]
            if re.fullmatch(rb"\[(?:\+|\d+(?:,\d+)*)?\](?:bool|u?int(?:8|16|32|64)|float(?:32|64))", datatype):
                types.append(array_parameters[direction, flags])
            elif not flags and datatype in scalar_types:
                types.append(scalar_types[datatype])
            else:
                raise ValueError(f"{self.name} parameter {column}: {datatype!r} flags={flags}")

    def publish(self, target, temporary):
        reads, writes = self.parameters(-1), self.parameters(1)
        slots = struct.pack("<HHB", len(reads), len(writes), 0) + reads + writes
        filename = self.name.split("/_")[1] + ".cu"
        source = self.read(f".src/cuda/{filename}".encode())
        created = self.read(".implementation/cuda/‥ctime".encode())
        if target is None:
            print(f"layout {self.name} ({len(reads)} -> {len(writes)})")
            return
        source_path = temporary / filename
        source_path.write_bytes(source)
        output = source_path.with_suffix(".cubin")
        device = target.path.decode().split("/")[-1]
        subprocess.run(["nvcc", "--cubin", f"-arch={device}", "-O3", source_path, "-o", output], check=True)
        binary = output.read_bytes()
        owner = created + self.name.encode() + target.implementation + b"\0"
        metadata = [(architecture, target.architecture), (signature, slots), (dependencies, owner),
                    (publication, struct.pack("<q", time.time_ns()))]
        check(space.kvspaceMakeIndex(*self.path(b"gpu/")), "gpu/")
        self.write(target.path, binary, f"[{len(binary)}]uint8".encode(), metadata)
        self.write(b".isa", target.architecture, b"[]char/utf8")
        print(f"/lib/{self.name}/{target.path.decode()}  {len(binary)} bytes")


@contextmanager
def holder(store):
    process = subprocess.Popen([runner, "holder", store], stdout=subprocess.PIPE, text=True)
    try:
        if not select.select([process.stdout], [], [], 20)[0] or process.stdout.readline().strip() != f"holder ready {store}":
            raise RuntimeError("CUDA holder did not start")
        yield process
    finally:
        process.terminate()
        if process.wait(timeout=15):
            raise RuntimeError("CUDA holder did not exit cleanly")
        process.stdout.close()


def run(options, temporary):
    target = None if options.layout_only else cuda_target()
    destination = temporary
    if options.publish:
        destination = options.publish.resolve()
        destination.mkdir()
    store = f"shm://{destination}/library"
    kernels = sorted(directory.glob("_*.cu"))
    examples = []
    subprocess.run([layout, "rwkernel", store, "clang", *sorted((project / "rwkernel").rglob("_*.c"))], check=True)
    subprocess.run([layout, "rwkernel", store, "nvcc", *kernels], check=True)
    for example in sorted(directory.glob("*.kv")):
        name = example.stem.split("-", 1)[1].replace("-", "_")
        expected = parse_expects(example)
        if not expected:
            raise ValueError(f"{example.name} needs an expected output")
        examples.append((example, f"tutorial/{name}", expected))
        subprocess.run([layout, example, store], check=True, stdout=subprocess.DEVNULL)
    if not examples:
        raise ValueError(f"No CUDA tutorials in {directory}")
    handle = space.kvspaceConnect(store.encode())
    if not handle:
        raise RuntimeError(store)
    try:
        for _, name, _ in examples:
            entry = Definition(handle, name).read(b".text/@[2]int32:0,0")
            if struct.unpack_from("<HH", entry) != (0, 0):
                raise ValueError(f"/lib/{name} must take no arguments and return no values")
        for kernel in kernels:
            Definition(handle, f"cuda/{kernel.stem}").publish(target, temporary)
    finally:
        space.kvspaceClose(handle)
    if options.layout_only:
        print(f"{len(examples)} CUDA tutorials laid out, no GPU execution")
        return
    with holder(store):
        for example, name, expected in examples:
            command = [runner, "run", store, f"/lib/{name}"]
            output = subprocess.check_output(command, text=True, timeout=30)
            matches, reason = _compare_lines(expected, output)
            if not matches:
                raise AssertionError(f"{example.name} {reason}")
            print(f"PASS {example.name}  {output.splitlines()}")
    if options.publish:
        print(store)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--layout-only", action="store_true")
    mode.add_argument("--publish", type=Path, metavar="NEW_DIRECTORY")
    with tempfile.TemporaryDirectory() as temporary_directory:
        run(parser.parse_args(), Path(temporary_directory))
