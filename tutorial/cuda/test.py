import argparse
import ctypes
import errno
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from functools import partial
import math
import os
from pathlib import Path
import re
import select
import socket
import struct
import subprocess
import sys
import tempfile
from threading import Event

directory = Path(__file__).resolve().parent
project = directory.parents[1]
sys.path.insert(0, str(project))
from tutorial.test import _compare_lines, parse_expects

extension = "dylib" if sys.platform == "darwin" else "so"
layout = project / "bin/kvlanglayout"
registration = project / "bin/rwkernellayout"
publisher = project / "bin/rwkernelcuda"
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
space.kvspaceFree.argtypes = path_arguments
space.kvspaceDeleteTree.argtypes = path_arguments
space.kvspaceResolveOffset.argtypes = (*path_arguments, ctypes.POINTER(length))
space.kvspaceRealloc.argtypes = (*path_arguments, length, length, ctypes.POINTER(length))

text_strict = 4
header_size = 16
inline, device_memory = 0, 3
language_type = 1


class Anchor(ctypes.Structure):
    _fields_ = [("node_offset", length), ("epoch", length), ("depth", length), ("flags", ctypes.c_uint32)]


class Target(ctypes.Structure):
    _fields_ = [("architecture", ctypes.c_char_p), ("path", ctypes.c_char_p), ("language", ctypes.c_char_p)]


def check(status, key):
    if status:
        raise OSError(-status, os.strerror(-status), key)


def address_of(handle, key, size, anchor, encoding):
    offset = length()
    check(space.kvspaceResolveOffset(handle, key, size, anchor, encoding, ctypes.byref(offset)), key)
    return space.kvspaceXvalueInProcessAddress(handle) + offset.value


class ByteSlice(ctypes.Structure):
    _fields_ = [("data", pointer), ("size", length)]

    def read(self):
        return ctypes.string_at(self.data, self.size)


class ResourceIdentity(ctypes.Structure):
    _fields_ = [("reclaimer", ByteSlice), ("allocation", ByteSlice)]


class Resource(ctypes.Structure):
    _fields_ = [("identity", ResourceIdentity), ("descriptor", ByteSlice),
                ("attributes", ByteSlice), ("storage", ctypes.c_uint8)]


space.kvspaceReadResource.argtypes = (*path_arguments, ctypes.POINTER(Resource), pointer, length, ctypes.POINTER(length))
space.kvspaceResourceState.argtypes = (pointer, ctypes.POINTER(ResourceIdentity), ctypes.POINTER(ctypes.c_int))


def device_resource(handle, key, anchor, datatype):
    size = length()
    assert space.kvspaceResolveOffset(handle, key, len(key), anchor, text_strict, ctypes.byref(size)) == -errno.EPERM
    resource = Resource()
    snapshot = ctypes.create_string_buffer(4352)
    check(space.kvspaceReadResource(handle, key, len(key), anchor, text_strict, ctypes.byref(resource),
                                    snapshot, len(snapshot), ctypes.byref(size)), key)
    assert resource.storage == device_memory and resource.identity.reclaimer.read() == b"deepx-heap-cuda"
    assert resource.attributes.read() == struct.pack("<BH", language_type, len(datatype)) + datatype
    data = resource.descriptor.read()
    allocation = resource.identity.allocation.read()
    assert len(data) == 96 and allocation == data[:56]
    return allocation, data


def resource_state(handle, allocation):
    owner = ctypes.create_string_buffer(b"deepx-heap-cuda")
    token = ctypes.create_string_buffer(allocation)
    identity = ResourceIdentity(ByteSlice(ctypes.addressof(owner), len(owner) - 1),
                                ByteSlice(ctypes.addressof(token), len(allocation)))
    result = ctypes.c_int()
    check(space.kvspaceResourceState(handle, ctypes.byref(identity), ctypes.byref(result)), allocation)
    return result.value


def verify_released(handle, allocation):
    assert resource_state(handle, allocation) == 0, "CUDA release did not finish before deletion returned"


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
        key = f"/lib/{name}/".encode()
        check(space.kvspaceAnchorOf(handle, key, len(key), None, text_strict, self.anchor), key)

    def path(self, key):
        return self.handle, key, len(key), self.anchor, text_strict

    def read(self, key):
        address = address_of(*self.path(key))
        return ctypes.string_at(address + header_size, length.from_address(address).value)


def publish(store, name, launch=None, *, check_only=False):
    command = [publisher, "check" if check_only else "publish", store, f"/lib/{name}"]
    if launch:
        command.append("--launch=" + ",".join(map(str, launch)))
    subprocess.run(command, check=True)


def register_variant(store, filename, source):
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / filename
        path.write_text(source)
        compiler = "nvcc" if path.suffix == ".cu" else "clang"
        subprocess.run([registration, store, compiler, path], check=True)


def verify_architectures(store, handle, target, compile_cpu):
    host = (project / "rwkernel/_bitxor.c").read_text().replace("def _bitxor(", "def arithmetic/_add(")
    host = host.replace("rwkernel_bitxor", "rwkernel_add").replace("left ^ right", "left + right")
    device = (directory / "_add.cu").read_text().replace("def cuda/_add(", "def arithmetic/_add(")
    nvidia = "gpu/nvidia"
    capability90 = nvidia + "/sm_90"
    capability75 = nvidia + "/sm_75"
    name = "/lib/arithmetic/_add"
    caller = '''def total(*int64 #left, *int64 #right) -> (*int64 #result) {
        *result = arithmetic/_add(*left, *right)
    }
    def calculate() -> () {
        answer:int64 = total(17, 25)
        println(answer)
    }'''

    def program(source):
        subprocess.run([layout, "/dev/stdin", store], input=source, text=True, check=True)

    def select(architecture):
        return subprocess.run([publisher, "check", store, "--arch=" + architecture, name],
                              text=True, capture_output=True)

    register_variant(store, "_add.c", host)
    register_variant(store, "_add.cu", device.replace("on " + nvidia, "on " + capability90))
    program(caller)
    entry = Definition(handle, "arithmetic/_add")
    assert space.kvspaceResolveOffset(*entry.path(b".isa"), ctypes.byref(length())) == -errno.ENOENT
    for other in (capability75, capability90 + "0"):
        result = select(other)
        assert result.returncode and other in result.stderr, result
    if target and target.architecture.decode() != capability90:
        rejected = subprocess.run([publisher, "publish", store, name], capture_output=True)
        assert rejected.returncode and target.architecture in rejected.stderr, rejected
    register_variant(store, "_add.cu", device)
    source = "def sum_source(*int64 #left, *int64 #right) -> (*int64 #result) { *result = *left + *right }"
    program(source)
    created, = struct.unpack("<q", Definition(handle, "sum_source").read("‥ctime".encode()))
    dependency = f"--depends=/lib/sum_source@{created}"
    total, = struct.unpack("<q", Definition(handle, "total").read("‥ctime".encode()))
    subprocess.run([publisher, "check", store, dependency, f"--depends=/lib/total@{total}", name], check=True)

    def reject(arguments, reason):
        result = subprocess.run([publisher, "check", store, *arguments], capture_output=True)
        assert result.returncode and not result.stdout and reason in result.stderr, result

    for wrong in ("", "0", "-1", "1.0", str(created + 1), str(1 << 64)):
        reject([f"--depends=/lib/sum_source@{wrong}", name], b"sum_source")
    reject([f"--depends=/lib/missing@{created}", name], b"missing")
    for timestamp in (created, created + 1):
        reject([dependency, f"--depends=/lib/sum_source@{timestamp}", name], b"duplicate rwfunc dependency")
    reject([name, dependency], b"--depends")
    reject([name, "/lib/missing/_sum"], b"missing")
    reject([f"--depends=/lib/{'a' * 4096}@{created}", name], b"dependency path too long")
    oversized = [f"--depends=/lib/f{index:03}{'a' * 1011}@{created}" for index in range(65)]
    reject([*oversized, name], b"too many source dependencies")
    for suffix in ("2", "/", "/turing/sm_75", "/sm_", "/sm_75/extra", "/sm_7x", "/_sm", "/9", "/cuda", "/../cpu"):
        invalid = select(nvidia + suffix)
        assert invalid.returncode and "invalid NVIDIA architecture" in invalid.stderr, invalid
    for architecture, selected in ((capability75, nvidia), (capability90, capability90), (capability90 + "0", nvidia)):
        result = select(architecture)
        assert not result.returncode and result.stdout.rstrip().endswith(f".src/{selected}/cuda/add.cu"), result
    if compile_cpu:
        compiler = project / "bin/v9"
        subprocess.run([compiler, "compile", store, name], check=True)
        native = entry.read(b".isa")
        assert native.startswith(b"cpu/")
        verify_function_targets(store, handle, native.decode())
        subprocess.run([compiler, "compile", store, "/lib/total"], check=True)
        assert Definition(handle, "_total").read(b".isa") == native
        assert execute(store, "/lib/calculate") == ["42"]
        specific = host.replace("left + right", "right + left")
        register_variant(store, "_add.c", specific.replace("\n", " on " + native.decode() + "\n", 1))
        assert space.kvspaceResolveOffset(*entry.path(b".isa"), ctypes.byref(length())) == -errno.ENOENT
        invalidated = subprocess.run([runner, "run", store, "/lib/calculate"], capture_output=True)
        assert invalidated.returncode and not invalidated.stdout, invalidated
        compiled = subprocess.run([compiler, "compile", store, name, "-Rpass=fusion"], capture_output=True, check=True)
        assert b".src/" + native + b"/c/add.c" in compiled.stderr
        register_variant(store, "_add.c", host.replace("left + right", "left + (right)"))
        assert entry.read(b".isa") == native
        subprocess.run([compiler, "compile", store, "/lib/total"], check=True)
        assert execute(store, "/lib/calculate") == ["42"]
    if target:
        subprocess.run([publisher, "publish", store, dependency, name], check=True)
        assert entry.read(b".isa") == target.architecture
        assert execute(store, "/lib/calculate") == ["42"]
        other = capability75 if target.architecture.decode() == capability90 else capability90
        rejected = subprocess.run([publisher, "publish", store, "--arch=" + other, name], capture_output=True)
        assert rejected.returncode and target.architecture in rejected.stderr, rejected
        assert entry.read(b".isa") == target.architecture
        program(source.replace("+", "-"))
        invalidated = subprocess.run([runner, "run", store, "/lib/calculate"], capture_output=True)
        assert invalidated.returncode and not invalidated.stdout, invalidated
        rejected = subprocess.run([publisher, "publish", store, dependency, name], capture_output=True)
        assert rejected.returncode and b"stale rwfunc dependency" in rejected.stderr, rejected
        if compile_cpu:
            rejected = subprocess.run([compiler, "check", store, "/lib/total"], capture_output=True)
            assert rejected.returncode and target.architecture in rejected.stderr, rejected
            subprocess.run([compiler, "compile", store, name, "--no-publish"], check=True)
            assert entry.read(b".isa") == target.architecture
            subprocess.run([compiler, "compile", store, name], check=True)
            assert entry.read(b".isa") == native
            assert execute(store, "/lib/calculate") == ["42"]
    print("PASS shared signature, architecture selection and rejection outside the declared scope")


def verify_function_targets(store, handle, native):
    source = """def targeted(*int64 #x) -> (*int64 #y) on ARCHITECTURE { *y = *x × *x }
def caller() -> () on cpu {
    result:int64 = targeted(9)
    println(result)
}
def remote(*int64 #x) -> (*int64 #y) on gpu/nvidia { *y = *x + 1 }
def relay(*int64 #x) -> (*int64 #y) { *y = remote(*x) }
def partial() -> (*int64 #y) on PREFIX { *y = 1 }"""

    def install(architecture):
        program = source.replace("ARCHITECTURE", architecture).replace("PREFIX", native[:-1])
        subprocess.run([layout, "/dev/stdin", store], input=program, text=True, check=True)

    install(native)
    compiler = project / "bin/v9"
    for function in ("partial", "remote", "relay"):
        rejected = subprocess.run([compiler, "compile", store, "/lib/" + function], capture_output=True)
        assert rejected.returncode and b"[unsupported-architecture]" in rejected.stderr, rejected
    bindings = ["--read=/lib/caller/.text/@[2]int32:1,-1", "--write=/squared"]
    execute(store, "/lib/targeted", bindings=bindings, error="[missing-target-artifact]")
    execute(store, "/lib/caller", error="[missing-target-artifact]")
    subprocess.run([compiler, "compile", store, "/lib/targeted"], check=True)
    assert Definition(handle, "_targeted").read(b".isa") == native.encode()
    assert execute(store, "/lib/caller") == ["81"]
    execute(store, execute(store, "/lib/targeted", 0, bindings=bindings))
    address = address_of(handle, b"/squared", len(b"/squared"), None, text_strict)
    assert ctypes.c_int64.from_address(address + header_size).value == 81
    install("gpu/nvidia")
    execute(store, "/lib/caller", error="[missing-target-artifact]")
    print("PASS ordinary function target, direct call, resume, nested calls and target changes")


def verify_documented_program(store, handle, target, packages):
    source = re.search(r"```kv\n(def square\(.*?\n})\n```", (project / "README.md").read_text(), re.S)[1]
    assert source in (project / "README_CN.md").read_text()
    subprocess.run([layout, "/dev/stdin", store], input=source, text=True, check=True)
    scope = Definition(handle, "square").read(b".target")
    assert scope == b"gpu/nvidia" and re.fullmatch(rb"gpu/nvidia/sm_[0-9]+", target.architecture)
    execute(store, "/lib/show", error="[missing-target-artifact]")
    compiler = [sys.executable, "-B", project / "workspace/676/tvm/compile.py", store, "square",
                "--publish", "--packages", packages]
    subprocess.run(compiler, check=True)
    entry = Definition(handle, "_square")
    assert entry.read(b".isa") == target.architecture
    assert entry.read(target.path)
    assert execute(store, "/lib/show") == ["16.0"]
    assert execute(store, execute(store, "/lib/show", 1)) == ["16.0"]
    host = "def host_values() -> (*[4]float64 #values) { *values = [1.0, 2.0, 3.0, 4.0] }"
    subprocess.run([layout, "/dev/stdin", store], input=host, text=True, check=True)
    execute(store, "/lib/host_values", bindings=["--write=/host_values"])
    execute(store, "/lib/square", bindings=["--read=/host_values", "--write=/squares"], error="[tensor-storage]")
    exact = target.architecture.decode()
    helper = f"def times(*float64 #x) -> (*float64 #y) on {exact} {{ *y = *x × *x }}"
    nested = source.replace("(*x)[index] × (*x)[index]", "times((*x)[index])")
    subprocess.run([layout, "/dev/stdin", store], input=helper + "\n" + nested, text=True, check=True)
    subprocess.run(compiler, check=True)
    assert execute(store, "/lib/show") == ["16.0"]
    paused = execute(store, "/lib/show", 1)
    subprocess.run([layout, "/dev/stdin", store], input=helper.replace("×", "+"), text=True, check=True)
    execute(store, paused, error="[stale-entry]")
    for other in (exact + "0", "cpu"):
        subprocess.run([layout, "/dev/stdin", store], input=helper.replace(exact, other), text=True, check=True)
        execute(store, "/lib/show", error="[invalid-entry]")
        rejected = subprocess.run(compiler, capture_output=True)
        assert rejected.returncode and f"/lib/times requires {other}".encode() in rejected.stderr, rejected
    print("PASS README on GPU, TVM publication, explicit download, resume and dependency targets")


def verify_grouped_entry(store, handle, target):
    group = "arithmetic/_forward"
    operator = group + "/_add"
    implementation = (directory / "_add.cu").read_text().replace("cuda/_add", operator)
    register_variant(store, "_add.cu", implementation)
    publish(store, operator, check_only=not target)
    member = Definition(handle, operator)
    source = b".src/gpu/nvidia/cuda/add.cu"
    assert member.read(source) == implementation.encode()
    if target:
        binary = member.read(target.path)
    forward = "def arithmetic/forward(*int64 #input) -> (*int64 #result) { *result = *input + 1 }"
    caller = """def arithmetic/calculate() -> () {
        value:int64 = arithmetic/forward(40)
        result:int64 = arithmetic/_forward/_add(value, 1)
        println(result)
    }"""
    for program, expected in [(forward + "\n" + caller, "42"), (forward.replace("+ 1", "+ 2"), "43")]:
        subprocess.run([layout, "/dev/stdin", store], input=program, text=True, check=True)
        parent = Definition(handle, group)
        assert space.kvspaceResolveOffset(*parent.path(b".isa"), ctypes.byref(length())) == -errno.ENOENT
        if target:
            assert execute(store, "/lib/arithmetic/calculate") == [expected]
        subprocess.run([project / "bin/v9", "compile", store, "/lib/arithmetic/forward"], check=True)
        assert parent.read(b".isa").startswith(b"cpu/")
        assert member.read(source) == implementation.encode()
        if target:
            assert member.read(b".isa") == target.architecture and member.read(target.path) == binary
            assert execute(store, "/lib/arithmetic/calculate") == [expected]
    print("PASS independent whole function and grouped CUDA operation")


def verify_publisher(store, handle, target):
    definition = Definition(handle, "cuda/_dot4")
    for name, settings in [
        ("tutorial/dot_product", []),
        ("cuda/_add", ["--launch=1,1,1,128,1,1,0"]),
        ("cuda/_dot4", ["--launch=1,1,0,128,1,1,0"]),
        ("cuda/_dot4", ["--launch=1,1,1,128,1,1,4294967296"]),
    ]:
        result = subprocess.run([publisher, "check", store, "/lib/cuda/_fill4", "/lib/" + name, *settings], capture_output=True)
        assert result.returncode == 1 and result.stderr and not result.stdout, name
    if target is None:
        assert space.kvspaceResolveOffset(*definition.path(b".isa"), ctypes.byref(length())) == -errno.ENOENT
        return
    address = address_of(*definition.path(target.path))
    size, attributes = struct.unpack("<QH", ctypes.string_at(address, 10))
    original = ctypes.string_at(address, header_size + size + attributes)
    for tail in (["--depends=/lib/sum_source@1"], ["/lib/cuda/_fill4", "--launch=1,1,1,1024,2,1,0"]):
        result = subprocess.run([publisher, "publish", store, "/lib/cuda/_dot4", *tail], capture_output=True)
        assert result.returncode and result.stderr and not result.stdout, result
        assert definition.read(b".isa") == target.architecture
        assert ctypes.string_at(address_of(*definition.path(target.path)), len(original)) == original
    print("PASS failed batch publication preserves the previous CUDA program")


@contextmanager
def holder(store, statistics=None):
    command = [runner, "holder", store]
    if statistics is not None:
        command.append("--statistics")
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=statistics, text=True)
    try:
        if not select.select([process.stdout], [], [], 20)[0] or process.stdout.readline().strip() != f"holder ready {store}":
            raise RuntimeError("CUDA holder did not start")
        yield process
    finally:
        process.terminate()
        if process.wait(timeout=15):
            raise RuntimeError("CUDA holder did not exit cleanly")
        process.stdout.close()


@contextmanager
def execution_channel(store, diagnostics=None):
    client, child = socket.socketpair()
    with child:
        process = subprocess.Popen([runner, "resume", store, f"--channel={child.fileno()}"],
                                   stdout=subprocess.PIPE, stderr=diagnostics, pass_fds=(child.fileno(),))
    client.settimeout(240)

    def submit(identifier, cancelled=None):
        request = f"{identifier}\n".encode()
        pending = bytearray()
        reply = None
        while reply is None or select.select([process.stdout], [], [], 0)[0]:
            if reply is None and cancelled is not None and cancelled.is_set():
                request += f"-{identifier}\n".encode()
                cancelled = None
            if request:
                client.sendall(request)
                request = b""
            ready, _, _ = select.select([process.stdout, client], [], [], 240)
            if not ready:
                raise TimeoutError(identifier)
            if process.stdout in ready:
                data = os.read(process.stdout.fileno(), 65536)
                if not data:
                    raise RuntimeError("execution process stopped")
                pending.extend(data)
                while b"\n" in pending:
                    line, _, pending = pending.partition(b"\n")
                    yield line.decode() + "\n"
            if client in ready:
                reply = responses.readline().split()
        if pending:
            yield pending.decode()
        if len(reply) != 2 or int(reply[0]) != int(identifier):
            raise RuntimeError(f"unexpected response {reply}")
        status = int(reply[1])
        if status:
            raise OSError(-status, os.strerror(-status), str(identifier))

    with process, client, client.makefile("rb") as responses:
        yield submit
    if process.returncode:
        raise RuntimeError(f"execution process exited with {process.returncode}")


def execute(store, entry, steps=None, error=None, bindings=()):
    start = entry.startswith("/")
    command = [runner, "call" if start else "resume", store, entry, *bindings]
    if steps is not None:
        command.append(f"--pauseafterinstructions={steps}")
    result = subprocess.run(command, capture_output=True, text=True, timeout=30)
    if error:
        assert result.returncode == 1 and error in result.stderr and not result.stdout, result
        return result.stderr
    result.check_returncode()
    if steps is not None:
        paused = re.fullmatch(r"paused vid=(\d+)\n", result.stderr)
        assert paused and not result.stdout and (start or paused[1] == entry), result
        return paused[1]
    assert not result.stderr, result
    return result.stdout.splitlines()


def invoke_channel(store, submit, entry, expected_error=None):
    cancelled = Event()
    if expected_error == errno.ECANCELED:
        cancelled.set()
    identifier = execute(store, entry, 0)
    try:
        output = "".join(submit(identifier, cancelled))
    except OSError as error:
        if error.errno != expected_error:
            raise
        return
    finally:
        subprocess.run([runner, "discard", store, identifier], check=True)
    if expected_error:
        raise AssertionError(f"{entry} completed despite {os.strerror(expected_error)}")
    return output


def verify_channel(store, examples, shape):
    with tempfile.TemporaryFile() as diagnostics, execution_channel(store, diagnostics) as submit:
        invoke = partial(invoke_channel, store, submit)
        invoke("/lib/tutorial/dot_product", errno.ECANCELED)
        for example, name, expected in examples:
            matches, reason = _compare_lines(expected, invoke(f"/lib/{name}"))
            if not matches:
                raise AssertionError(f"{example.name} {reason}")
        source = directory / "_dot4.cu"
        entry = "/lib/tutorial/dot_product"
        assert invoke(entry).splitlines() == ["5.5"]
        subprocess.run([registration, store, "nvcc", source], check=True)
        assert invoke(entry).splitlines() == ["5.5"]
        register_variant(store, source.name, source.read_text().replace("+= left", "-= left"))
        invoke(entry, errno.ESTALE)
        publish(store, "cuda/_dot4", shape)
        assert invoke(entry).splitlines() == ["-5.5"]
        subprocess.run([registration, store, "nvcc", source], check=True)
        publish(store, "cuda/_dot4", shape)
        assert invoke(entry).splitlines() == ["5.5"]
        diagnostics.seek(0)
        assert diagnostics.read().count(b"[stale-entry]") == 1
    print("PASS cancellation, deferred starts, unchanged and replaced CUDA programs in one process")


def verify_resume(store, handle, example, inputs, output, expected, printed):
    identifier = execute(store, f"/lib/tutorial/{example}", 2)
    root = f"/vthread/@uint64:{identifier}/".encode()
    thread = ctypes.pointer(Anchor())
    check(space.kvspaceAnchorOf(handle, root, len(root), None, text_strict, thread), root)

    def address_of_slot(name):
        key = (name if name.startswith("‥") else "@uint32:1/" + name).encode()
        return address_of(handle, key, len(key), thread, text_strict)

    def value(name, storage, datatype):
        if storage == device_memory:
            allocation, data = device_resource(handle, f"@uint32:1/{name}".encode(), thread, datatype)
            dimensions = datatype[1:datatype.index(b"]")].split(b",")
            assert struct.unpack_from("<Q", data, 88)[0] == math.prod(map(int, dimensions)) * 8
            assert resource_state(handle, allocation) == 1
            return allocation, data
        address = address_of_slot(name)
        size, attributes, kind = struct.unpack("<QHB", ctypes.string_at(address, 11))
        body = address + header_size
        metadata = ctypes.string_at(body + size, attributes)
        assert kind == storage and metadata.startswith(struct.pack("<BH", language_type, len(datatype)) + datatype), name
        data = ctypes.string_at(body, size)
        return address, data

    def absent(name):
        try:
            address_of_slot(name)
        except FileNotFoundError:
            return
        raise AssertionError(f"{name} was not released")

    def position(row):
        assert value("‥pc", inline, b"[2]uint32")[1] == struct.pack("<II", 1, row)
        assert value("‥status", inline, b"[]char/utf8")[1] == b"paused"

    position(3)
    tensors = {name: value(name, device_memory, datatype) for name, datatype in inputs.items()}
    assert len(set(data for _, data in tensors.values())) == len(inputs)
    absent("result")
    execute(store, identifier, 1)
    position(4)
    for name, datatype in inputs.items():
        assert value(name, device_memory, datatype) == tensors[name]
    name, datatype = output
    product = value(name, device_memory, datatype)
    if name not in inputs:
        assert product[1] not in [data for _, data in tensors.values()]
    absent("result")
    execute(store, identifier, 1)
    position(5)
    assert value(name, device_memory, datatype) == product
    assert value("result", inline, datatype)[1] == struct.pack(f"<{len(expected)}d", *expected)
    assert execute(store, identifier) == printed
    assert value("‥status", inline, b"[]char/utf8")[1] == b"done"
    for key in set(inputs) | {name}:
        absent(key)
    for allocation, _ in [*tensors.values(), product]:
        verify_released(handle, allocation)
    execute(store, identifier, error=f"kvlang resume {identifier}:")
    print(f"PASS {example} vid={identifier} across four processes")


def verify_launch_geometry(store, handle, target, shape):
    assert execute(store, "/lib/tutorial/dot_product") == ["5.5"]
    address = address_of(*Definition(handle, "cuda/_dot4").path(target.path))
    size, attributes = struct.unpack("<QH", ctypes.string_at(address, 10))
    record = address + header_size + size + attributes - 28
    assert ctypes.string_at(record, 28) == struct.pack("<7I", *shape)
    for invalid in [(1, 0, 1, 1, 2, 1, 16), (1, 2, 1, 1024, 2, 1, 16), (1, 2, 1, 1, 2, 1, 1 << 30)]:
        ctypes.memmove(record, struct.pack("<7I", *invalid), 28)
        execute(store, "/lib/tutorial/dot_product", error="[invalid-entry]")
    ctypes.memmove(record, struct.pack("<7I", *shape), 28)
    assert execute(store, "/lib/tutorial/dot_product") == ["5.5"]
    print("PASS two-dimensional launch, shared memory size and invalid dimensions")


def publish_features(store, counts, check_only):
    activation = (directory / "_relu.cu").read_text().replace("cuda/_relu", "features/_relu").replace("[+]", "[]")
    register_variant(store, "_relu.cu", activation)
    source = '''def Features/ {
        values:[]float64
    }
    def upload_features(*[]float64 #input) -> (*Features/ #state) {
        (*state)/values = cuda/_h2d(*input)
    }
    def activate_features(*[]float64 #input) -> (*[]float64 #output) {
        state/:Features/ = upload_features(*input)
        state/values = features/_relu()
        *output = cuda/_d2h(state/values)
    }'''
    for count in counts:
        values = ", ".join(str(float(index - 1)) for index in range(count))
        source += f'\ndef values{count}() -> (*[]float64 #out) {{ *out = ndarray/_fill({values}) }}'
    subprocess.run([layout, "/dev/stdin", store], input=source, text=True, check=True)
    publish(store, "features/_relu", check_only=check_only)


def verify_feature_lengths(store, handle, counts):
    for count in counts:
        execute(store, f"/lib/values{count}", bindings=[f"--write=/data{count}"])
        bindings = [f"--read=/data{count}", f"--write=/output{count}"]
        identifier = execute(store, "/lib/activate_features", 3, bindings=bindings)
        key = f"/vthread/@uint64:{identifier}/@uint32:1/state/values".encode()
        datatype = f"[{count}]float64".encode()
        tensor = device_resource(handle, key, None, datatype)
        execute(store, identifier, 1)
        assert device_resource(handle, key, None, datatype) == tensor
        assert execute(store, identifier) == []
        verify_released(handle, tensor[0])
        destination = f"/output{count}".encode()
        address = address_of(handle, destination, len(destination), None, text_strict)
        result = struct.unpack(f"<{count}d", ctypes.string_at(address + header_size, count * 8))
        assert result == tuple(max(0, index - 1) for index in range(count))
    print("PASS runtime array lengths in CUDA structure fields across upload, resume and release")


def verify_tensor_reads(store, compile_cpu):
    source = """def size_of(*[]bit #value) -> (*int64 #size) { *size = xvalue/_bodylen(*value) }
def size_of_tensor(*[4]float64 #data) -> (*int64 #size) { *size = size_of(*data) }
def checked_size(*[256]bit #data) -> (*int64 #size) { *size = size_of(*data) }
def descriptor_size(*[768]bit #data) -> () {}
def select_read(*[4]float64 #data, *bool #element) -> (*int64 #result) {
    if (*element) { *result = _int64((*data)[0]) } else { *result = size_of(*data) }
}
def metadata(*[4]float64 #data) -> () {
    println(xvalue/_langtype(*data), size_of_tensor(*data), checked_size(*data), select_read(*data, false))
}
def content(*[4]float64 #data) -> () { println(select_read(*data, true)) }
def copy_tensor(*[4]float64 #source) -> (*[4]float64 #target) { *target = _copy(*source) }
def host_tensor() -> (*[4]float64 #target) { *target = [1.0, 2.0, 3.0, 4.0] }"""
    subprocess.run([layout, "/dev/stdin", store], input=source, text=True, check=True)
    bindings = ["--read=/weights"]
    execute(store, "/lib/host_tensor", bindings=["--write=/host_tensor"])
    for compiled in range(1 + compile_cpu):
        if compiled:
            for name in ("size_of", "size_of_tensor", "checked_size", "select_read", "_copy"):
                subprocess.run([project / "bin/v9", "compile", store, "/lib/" + name], check=True)
        assert execute(store, "/lib/metadata", bindings=bindings) == ["[4]float64 32 32 32"]
        execute(store, "/lib/descriptor_size", error="[bit-width]", bindings=bindings)
        site = execute(store, "/lib/content", error="[tensor-storage]", bindings=bindings)
        assert "/lib/select_read/.text/" in site, site
        for source_key, target in (("/weights", "/host_tensor"), ("/host_tensor", "/weights")):
            site = execute(store, "/lib/copy_tensor", error="[tensor-storage]",
                           bindings=["--read=" + source_key, "--write=" + target])
            assert "/lib/copy_tensor/.text/[1,0]" in site, site


def verify_shared_tensor(store, handle, compile_cpu):
    key = b"/weights"
    destination = b"/output"
    execute(store, "/lib/tutorial/initialize_weights", bindings=["--write=/weights"])
    original = device_resource(handle, key, None, b"[4]float64")
    verify_tensor_reads(store, compile_cpu)
    options = ["--read=/weights", "--write=/output"]
    identifier = execute(store, "/lib/tutorial/predict", 3, bindings=options)
    state = f"/vthread/@uint64:{identifier}/@uint32:1/state/".encode()
    anchor = ctypes.pointer(Anchor())
    check(space.kvspaceAnchorOf(handle, state, len(state), None, text_strict, anchor), state)

    def activations():
        return (device_resource(handle, b"input", anchor, b"[4]float64"),
                device_resource(handle, b"score", anchor, b"[1]float64"))

    intermediate = activations()
    execute(store, identifier, 5)
    assert activations() == intermediate
    assert execute(store, identifier) == []
    for allocation, _ in intermediate:
        verify_released(handle, allocation)

    def predictions():
        address = address_of(handle, destination, len(destination), None, text_strict)
        return struct.unpack("<dd", ctypes.string_at(address + header_size, 16))

    assert predictions() == (-3.0, -2.0)
    assert execute(store, "/lib/tutorial/print_predictions", bindings=["--read=/output"]) == ["-3.0 -2.0"]
    execute(store, "/lib/tutorial/activate_weights", bindings=["--write=/weights"])
    execute(store, "/lib/tutorial/predict", bindings=options)
    assert predictions() == (3.0, 4.0)
    assert execute(store, "/lib/tutorial/print_predictions", bindings=["--read=/output"]) == ["3.0 4.0"]
    identifier = execute(store, "/lib/tutorial/predict", 3, bindings=options)
    state = f"/vthread/@uint64:{identifier}/@uint32:1/state/".encode()
    check(space.kvspaceAnchorOf(handle, state, len(state), None, text_strict, anchor), state)
    abandoned = activations()

    def discard():
        return subprocess.run([runner, "discard", store, identifier], capture_output=True, timeout=10).returncode

    with ThreadPoolExecutor(4) as workers:
        results = [workers.submit(discard) for _ in range(4)]
        assert sorted(result.result() for result in results) == [0, 1, 1, 1]
    for allocation, _ in abandoned:
        verify_released(handle, allocation)
    assert space.kvspaceAnchorOf(handle, state, len(state), None, text_strict, anchor) == -errno.ENOENT
    assert subprocess.run([runner, "resume", store, identifier], capture_output=True, timeout=10).returncode == 1
    assert predictions() == (3.0, 4.0)
    assert device_resource(handle, key, None, b"[4]float64") == original
    check(space.kvspaceFree(handle, key, len(key), None, text_strict), key)
    verify_released(handle, original[0])
    print("PASS caller-owned CUDA weights, nested activation reuse, exclusive resume and discard")


def check_holder(store, *keys, held=True):
    result = subprocess.run([runner, "holder", store, "--check", *keys], capture_output=True, timeout=10)
    assert result.returncode == (0 if held else 1), result.stderr
    if not held:
        assert keys[-1] in result.stderr


def verify_external_release(store, handle):
    identifier = execute(store, "/lib/tutorial/dot_product", 2)
    thread = f"/vthread/@uint64:{identifier}/".encode()
    left = thread + b"@uint32:1/left"
    right = thread + b"@uint32:1/right"
    first, _ = device_resource(handle, left, None, b"[4]float64")
    second, _ = device_resource(handle, right, None, b"[4]float64")
    check_holder(store, left, right)
    assert device_resource(handle, left, None, b"[4]float64")[0] == first
    check(space.kvspaceFree(handle, left, len(left), None, text_strict), left)
    check_holder(store, right, left, held=False)
    verify_released(handle, first)
    assert resource_state(handle, second) == 1
    check(space.kvspaceDeleteTree(handle, thread, len(thread), None, text_strict), thread)
    check_holder(store, right, held=False)
    verify_released(handle, second)
    print("PASS external key and tree removal without a runtime process")


def verify_lifetime(store):
    identifier = execute(store, "/lib/tutorial/mixed", 1)
    assert execute(store, identifier) == ["40"]
    execute(store, "/lib/tutorial/activation", error="[device-holder]")
    with holder(store):
        duplicate = subprocess.run([runner, "holder", store], capture_output=True, timeout=10)
        assert duplicate.returncode == 1 and b"kvlang holder:" in duplicate.stderr
        identifier = execute(store, "/lib/tutorial/activation", 2)
        abandoned = execute(store, "/lib/tutorial/activation", 2)
        values = f"/vthread/@uint64:{identifier}/@uint32:1/values".encode()
        check_holder(store, values)
    check_holder(store, values, held=False)
    handle = space.kvspaceConnect(store.encode())
    try:
        root = f"/vthread/@uint64:{abandoned}/".encode()
        key = root + b"@uint32:1/values"
        allocation, _ = device_resource(handle, key, None, b"[2,2]float64")
        assert space.kvspaceFree(handle, key, len(key), None, text_strict) == -errno.ECONNREFUSED
        assert resource_state(handle, allocation) == 1
        with holder(store):
            check_holder(store, values, held=False)
            check_holder(store, key, held=False)
            assert space.kvspaceDeleteTree(handle, root, len(root), None, text_strict) == -errno.ECONNREFUSED
            assert device_resource(handle, key, None, b"[2,2]float64")[0] == allocation
            error = execute(store, identifier, error="[stale-device-memory]")
    finally:
        space.kvspaceClose(handle)
    assert "/lib/tutorial/activation/.text/[3,0]" in error
    print("PASS scalar resume, missing holder, duplicate holder, unavailable owner and expired allocation")


def run(options, temporary):
    target = None if options.layout_only else cuda_target()
    launch = (1, 2, 1, 1, 2, 1, 16)
    counts = (4, 131)
    destination = temporary
    if options.publish:
        destination = options.publish.resolve()
        destination.mkdir()
    store = f"shm://{destination}/library"
    kernels = sorted(directory.glob("_*.cu"))
    examples = []
    subprocess.run([registration, store, "clang", *sorted((project / "rwkernel").rglob("_*.c"))], check=True)
    subprocess.run([layout, project / "stdlib/print.kv", store], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([registration, store, "nvcc", *kernels], check=True)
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
        subprocess.run([publisher, "check" if options.layout_only else "publish", store,
                        *(f"/lib/cuda/{kernel.stem}" for kernel in kernels)], check=True)
        if not options.publish:
            verify_architectures(store, handle, target, options.v9)
            if options.v9:
                verify_grouped_entry(store, handle, target)
            verify_publisher(store, handle, target)
            publish(store, "cuda/_dot4", launch, check_only=options.layout_only)
            publish_features(store, counts, options.layout_only)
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
        if not options.publish:
            handle = space.kvspaceConnect(store.encode())
            try:
                if options.tvmpackages:
                    verify_documented_program(store, handle, target, options.tvmpackages)
                verify_launch_geometry(store, handle, target, launch)
                verify_channel(store, examples, launch)
                verify_feature_lengths(store, handle, counts)
                verify_shared_tensor(store, handle, options.v9)
                verify_external_release(store, handle)
                verify_resume(store, handle, "dot_product", {"left": b"[4]float64", "right": b"[4]float64"},
                              ("product", b"[1]float64"), [5.5], ["5.5"])
                verify_resume(store, handle, "activation", {"values": b"[2,2]float64"},
                              ("values", b"[2,2]float64"), [0.0, 0.0, 0.0, 2.5], ["0.0", "2.5"])
            finally:
                space.kvspaceClose(handle)
    if options.publish:
        print(store)
    else:
        with tempfile.TemporaryFile(mode="w+") as report:
            with holder(store, report):
                assert execute(store, "/lib/tutorial/activation") == ["0.0", "2.5"]
            report.seek(0)
            summary = report.read().strip()
            statistics = re.fullmatch(r"cuda holder allocations=1 released=1 peak_tensor_bytes=32 peak_capacity_bytes=(\d+)", summary)
            assert statistics and int(statistics[1]) >= 32, summary
            print(f"PASS {summary}")
        verify_lifetime(store)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--v9", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--layout-only", action="store_true")
    mode.add_argument("--publish", type=Path, metavar="NEW_DIRECTORY")
    mode.add_argument("--tvmpackages", type=Path, metavar="DIRECTORY")
    with tempfile.TemporaryDirectory() as temporary_directory:
        run(parser.parse_args(), Path(temporary_directory))
