import argparse
import base64
import ctypes as native
import errno
import inspect
import json
import random
import re
import shlex
import struct
import subprocess
import sys
import tempfile
from ctypes import POINTER, byref, c_char_p, c_int, c_size_t, c_uint, c_uint64, c_void_p
from pathlib import Path


PROJECT = Path(__file__).resolve().parents[3]
POINTER_PARAMETER = 4
REQUIRED_READ = 8
CONDITIONAL_WRITE = 128
VISITOR = native.CFUNCTYPE(None, c_void_p, c_uint, c_int, c_void_p, c_size_t, c_void_p,
                           c_size_t, c_uint64, c_int, c_int, c_void_p, c_size_t)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def library(name):
    extension = "dylib" if sys.platform == "darwin" else "so"
    return native.CDLL(str(PROJECT / "lib" / f"lib{name}.{extension}"))


def bind(module, name, result, *parameters):
    function = getattr(module, name)
    function.restype = result
    function.argtypes = parameters
    return function


def read_function(handle, function):
    rows = {}

    @VISITOR
    def collect(context, row, column, name, size, kind, length, bits, line, offset, characters, count):
        value = native.string_at(characters, count) if count else bits
        rows.setdefault(row, {})[column] = (
            native.string_at(name, size).decode(), native.string_at(kind, length).decode(), value
        )

    visit = bind(library("kvlanglayout"), "kvlangLayoutVisitFunction", c_int,
                 c_void_p, c_char_p, c_void_p, VISITOR, c_char_p, c_uint)
    error = native.create_string_buffer(4096)
    status = visit(handle, function.encode(), None, collect, error, len(error))
    require(status >= 0, error.value.decode())

    def operand(cell):
        name, kind, bits = cell
        if name:
            require(re.fullmatch(r"[A-Za-z_]\w*|\*\[0,-?[1-9]\d*\]", name), f"nonlocal path {name}")
            return name
        if kind == "uint8":
            return kind, int.from_bytes(bits, "little")
        require(kind in ("int64", "float64"), f"unsupported literal {kind}")
        return struct.unpack("<q" if kind == "int64" else "<d", bits.to_bytes(8, "little"))[0]

    parameters = rows.pop(0)
    instructions = []
    arrays = {}
    for number in range(1, len(rows) + 1):
        row = rows[number]
        operation, _, flags = row[0]
        reads = tuple(operand(row[key]) for key in sorted(row, reverse=True) if key < 0)
        writes = tuple(operand(row[key]) for key in sorted(row) if key > 0)
        if operation == "ndarray/_fill" and not writes[0].startswith("*"):
            arrays[writes[0]] = row[1][1]
        instructions.append((operation, reads, writes, flags & 1))
    return parameters, instructions, arrays


def signature(parameters):
    require(1 in parameters and 2 not in parameters and -1 in parameters,
            "expected read parameters and exactly one write parameter")
    kind = parameters[1][1]
    for column, (name, actual, flags) in parameters.items():
        effect = REQUIRED_READ if column < 0 else CONDITIONAL_WRITE
        require(actual == kind and flags in (POINTER_PARAMETER, POINTER_PARAMETER | effect),
                f"{name} must be a one-way pointer to {kind}")
        require(re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", name), f"invalid buffer name {name}")
    names = [parameters[-position][0] for position in range(1, len(parameters))]
    return names, parameters[1][0], kind


def elementwise_plan(handle, function, load=read_function):
    require(re.fullmatch(r"(?:[A-Za-z]\w*/)*[A-Za-z]\w*", function), "expected an ordinary function name")
    parameters, instructions, _ = load(handle, function)
    inputs, output, kind = signature(parameters)
    shape = re.fullmatch(r"\[([1-9]\d*)\]float64", kind)
    require(shape, "expected a fixed-size float64 vector result")
    length = int(shape[1])
    require(len(instructions) >= 9, "expected a complete vector loop")
    index, = instructions[0][2]
    condition, = instructions[2][2]
    successor, = instructions[-4][2]
    header = [
        ("_copy", (0,), (index,), 0),
        ("_goto", (3,), (), 0),
        ("_lt", (index, length), (condition,), 0),
        ("_branch", (condition, 5, len(instructions)), (), 0),
    ]
    footer = [
        ("_add", (index, 1), (successor,), 0),
        ("_copy", (successor,), (index,), 0),
        ("_goto", (3,), (), 0),
        ("_return", (), (), 0),
    ]
    require(instructions[:4] == header and instructions[-4:] == footer,
            "expected one loop from zero to the vector length with unit stride")
    operations = []
    result_slot = "*[0,1]"
    vectors = {f"*[0,-{position + 1}]": position for position in range(len(inputs))}

    def inline(body, arguments, stack):
        bindings = {f"*[0,-{position}]": value for position, value in enumerate(arguments, 1)}

        def resolve(name):
            if isinstance(name, float):
                return name
            require(name in bindings, f"unbound or loop-carried operand {name}")
            return bindings[name]

        for operation, reads, writes, call in body:
            destination, = writes
            require(destination not in bindings and (len(stack) > 1 or destination != index),
                    f"redefinition of {destination}")
            if call:
                require(operation not in stack, f"recursive call to {operation}")
                slots, nested, _ = load(handle, operation)
                names, _, scalar = signature(slots)
                require(scalar == "float64" and len(names) == len(reads)
                        and nested[-1] == ("_return", (), (), 0), f"unsupported call to {operation}")
                value = inline(nested[:-1], list(map(resolve, reads)), stack + (operation,))
            elif operation == "ndarray/_at":
                require(len(stack) == 1 and reads[1:] == (index,) and reads[0] in vectors,
                        "only same-index input reads are parallel")
                value = vectors[reads[0]]
            elif operation == "ndarray/_set":
                require(len(stack) == 1 and reads[0] == index and destination == result_slot,
                        "only same-index output writes are parallel")
                value = resolve(reads[1])
            elif operation == "_copy":
                value = resolve(reads[0])
            else:
                require(operation in ("_add", "_sub", "_mul") and len(reads) == 2, operation)
                value = len(inputs) + len(operations)
                operations.append((operation, *map(resolve, reads)))
            bindings[destination] = value
        return resolve(result_slot)

    body = instructions[4:-4]
    require(body[-1][0] == "ndarray/_set", "expected a final vector store")
    result = inline(body, (), (function,))
    return dict(function=function, length=length, inputs=inputs, output=output,
                operations=operations, result=result)


def run_reference(connection, space, plan):
    storage = library("kvspace")
    create = bind(library("kvlang_xvalue"), "kvlangXvalueNewT", c_void_p,
                  c_void_p, c_char_p, c_char_p, c_uint, c_char_p)
    resolve = bind(storage, "kvspaceResolveOffset", c_int, c_void_p, c_char_p,
                   c_uint64, c_void_p, c_int, POINTER(c_uint64))
    address = bind(storage, "kvspaceXvalueInProcessAddress", c_void_p, c_void_p)
    length = plan["length"]
    generator = random.Random(676)
    arguments = []
    buffers = []
    for name in plan["inputs"]:
        data = struct.pack(f"<{length}d", *(generator.uniform(-3, 3) for _ in range(length)))
        key = "/input_" + name
        require(create(space, key.encode(), data, len(data), f"[{length}]float64".encode()), key)
        arguments.append("--read=" + key)
        buffers.append(base64.b64encode(data).decode())
    subprocess.run([PROJECT / "bin/kvlang", "call", connection, "/lib/" + plan["function"],
                    *arguments, "--write=/output"], check=True)
    offset = c_uint64()
    require(resolve(space, b"/output", 7, None, 4, byref(offset)) == 0, "missing output")
    wire = address(space) + offset.value
    require(c_uint64.from_address(wire).value == length * 8, "unexpected output size")
    return buffers, native.string_at(wire + 16, length * 8)


def frontend(source, function):
    layout = library("kvlanglayout")
    publish = bind(layout, "kvlangLayoutFile", c_int, c_char_p, c_char_p, c_char_p,
                   c_uint, c_char_p, c_uint)
    open_library = bind(layout, "kvlangLayoutOpenLibrary", c_void_p, c_char_p, POINTER(c_void_p))
    close = bind(layout, "kvlangLayoutCloseLibrary", None, c_void_p)
    with tempfile.TemporaryDirectory() as directory:
        connection = "shm://" + directory + "/library"
        kernels = sorted((PROJECT / "rwkernel").rglob("_*.c"))
        subprocess.run([PROJECT / "bin/rwkernellayout", connection, "clang", *kernels],
                       check=True, stdout=subprocess.DEVNULL)
        error = native.create_string_buffer(4096)
        entry = native.create_string_buffer(4096)
        status = publish(str(source).encode(), connection.encode(), entry, len(entry), error, len(error))
        require(status == 0, error.value.decode())
        space = c_void_p()
        handle = open_library(connection.encode(), byref(space))
        require(handle, "cannot open temporary KVSpace")
        try:
            plan = elementwise_plan(handle, function)
            buffers, expected = run_reference(connection, space, plan)
            return plan, buffers, expected
        finally:
            close(handle)


class Anchor(native.Structure):
    _fields_ = [("node_offset", c_uint64), ("epoch", c_uint64), ("depth", c_uint64), ("flags", native.c_uint32)]


class Target(native.Structure):
    _fields_ = [("architecture", c_char_p), ("path", c_char_p), ("language", c_char_p)]


def publication_plan(connection, function):
    layout = library("kvlanglayout")
    storage = library("kvspace")
    open_library = bind(layout, "kvlangLayoutOpenLibrary", c_void_p, c_char_p, POINTER(c_void_p))
    close = bind(layout, "kvlangLayoutCloseLibrary", None, c_void_p)
    anchor_of = bind(storage, "kvspaceAnchorOf", c_int, c_void_p, c_char_p, c_uint64, c_void_p, c_int, POINTER(Anchor))
    resolve = bind(storage, "kvspaceResolveOffset", c_int, c_void_p, c_char_p, c_uint64, c_void_p, c_int, POINTER(c_uint64))
    address = bind(storage, "kvspaceXvalueInProcessAddress", c_void_p, c_void_p)
    dependencies = {}
    runtime = library("runtimec3")
    require(hasattr(runtime, "rwkernel_cuda_target"), "build runtimec3 with KVLANG_CUDA=ON")
    device = bind(runtime, "rwkernel_cuda_target", POINTER(Target))()
    require(device, "no supported CUDA device")
    architecture = device.contents.architecture.decode()

    def load(handle, name):
        path = f"/lib/{name}/".encode()
        directory = Anchor()
        require(anchor_of(space, path, len(path), None, 4, byref(directory)) == 0, f"missing {path.decode()}")

        def value(key):
            offset = c_uint64()
            status = resolve(space, key, len(key), byref(directory), 3, byref(offset))
            if status == -errno.ENOENT and key == b".target":
                return b"cpu"
            require(not status, f"cannot read {(path + key).decode()}")
            wire = address(space) + offset.value
            return native.string_at(wire + 16, c_uint64.from_address(wire).value)

        created, = struct.unpack("<q", value("‥ctime".encode()))
        require(dependencies.setdefault(name, created) == created, f"{name} changed during compilation")
        scope = value(b".target").decode()
        require((architecture + "/").startswith(scope + "/"),
                f"/lib/{name} requires {scope}, device is {architecture}")
        return read_function(handle, name)

    space = c_void_p()
    handle = open_library(connection.encode(), byref(space))
    require(handle, "cannot open KVSpace")
    try:
        plan = elementwise_plan(handle, function, load)
        return dict(plan, architecture=architecture, dependencies=dependencies)
    finally:
        close(handle)


def compile_cuda(plan, buffers):
    import base64
    import operator
    import re
    import numpy
    import tvm
    import tvm_ffi
    from tvm.support import nvcc

    device = tvm.cuda(0)
    architecture = "sm_" + device.compute_version.replace(".", "")
    if buffers is None and plan["architecture"].split("/")[-1] != architecture:
        raise ValueError(f"compiler targets {architecture}, publication requires {plan['architecture']}")
    target = tvm.target.Target({"kind": "cuda", "arch": architecture})
    shape = (plan["length"],)
    width = len(str(len(plan["inputs"])))
    reads = [f"read{position:0{width}d}_{name}" for position, name in enumerate(plan["inputs"], 1)]
    write = "write1_" + plan["output"]
    inputs = [tvm.te.placeholder(shape, "float64", name) for name in reads]
    arithmetic = {"_add": operator.add, "_sub": operator.sub, "_mul": operator.mul}

    def element(index):
        expressions = [tensor[index] for tensor in inputs]

        def resolve(reference):
            if isinstance(reference, float):
                bits = numpy.float64(reference).view(numpy.int64).item()
                return tvm.tirx.call_pure_extern("float64", "__longlong_as_double", tvm.tirx.const(bits, "int64"))
            return expressions[reference]

        for operation, left, right in plan["operations"]:
            expressions.append(arithmetic[operation](resolve(left), resolve(right)))
        return resolve(plan["result"])

    output = tvm.te.compute(shape, element, name=write)
    name = plan["function"].split("/")[-1]
    function = tvm.te.create_prim_func([*inputs, output]).with_attr("global_symbol", name)
    schedule = tvm.s_tir.Schedule(tvm.IRModule({name: function}))
    block = schedule.get_sblock(write, func_name=name)
    axis, = schedule.get_loops(block)
    group, thread = schedule.split(axis, factors=[None, 128])
    schedule.bind(group, "blockIdx.x")
    schedule.bind(thread, "threadIdx.x")
    artifacts = {}

    @tvm_ffi.register_global_func("tvm_callback_cuda_compile", override=True)
    def assemble(source):
        parameters = re.search(rf"\b{name}_kernel\(([^)]*)\)\s*\{{", source)[1]
        order = [parameter.split()[-1] for parameter in parameters.split(",")]
        if order != [*reads, write]:
            raise ValueError(f"unexpected CUDA parameter order {order}")
        if buffers is None:
            source = re.sub(rf"\b{name}_kernel\b", "_" + name, source)
        binary = nvcc.compile_cuda(source, target_format="cubin", arch=architecture,
                                   options=["--ftz=false", "--prec-div=true", "--prec-sqrt=true", "--fmad=false"],
                                   compiler="nvcc")
        artifacts["source"] = source
        artifacts["binary"] = base64.b64encode(binary).decode()
        return binary

    executable = tvm.compile(schedule.mod, target=target)
    if buffers is None:
        return dict(architecture=plan["architecture"], binary=artifacts["binary"])
    tensors = [tvm.runtime.tensor(numpy.frombuffer(base64.b64decode(data), dtype="<f8"), device)
               for data in buffers]
    result = tvm.runtime.tensor(numpy.full(shape, numpy.nan), device)
    executable[name](*tensors, result)
    actual = result.numpy().tobytes()
    return dict(device=device.device_name, architecture=architecture, schedule=schedule.mod.script(),
                actual=base64.b64encode(actual).decode(), **artifacts)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", help=".kv file for a comparison, or a KVSpace connection with --publish")
    parser.add_argument("function")
    parser.add_argument("--host")
    parser.add_argument("--packages", required=True, type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--output", type=Path)
    mode.add_argument("--publish", action="store_true")
    options = parser.parse_args()
    if options.publish:
        plan = publication_plan(options.source, options.function)
        buffers = None
    else:
        plan, buffers, expected = frontend(Path(options.source), options.function)
    program = inspect.getsource(compile_cuda) + "\nimport json, sys\nprint(json.dumps(compile_cuda(*json.load(sys.stdin))))"
    command = ["env", f"PYTHONPATH={options.packages}",
               f"LD_LIBRARY_PATH={options.packages}/nvidia/cu13/lib:/usr/local/cuda/lib64",
               "PATH=/usr/local/cuda/bin:/usr/bin:/bin", "TVM_FFI_DISABLE_TORCH_C_DLPACK=1",
               "python3", "-c", program]
    if options.host:
        command = ["ssh", "-T", "-o", "BatchMode=yes", options.host, shlex.join(command)]
    response = subprocess.run(command, input=json.dumps([plan, buffers]), text=True,
                              stdout=subprocess.PIPE, check=True)
    artifacts = json.loads(response.stdout)
    if options.publish:
        prefix, _, name = options.function.rpartition("/")
        entry = f"/lib/{prefix}/_{name}" if prefix else f"/lib/_{name}"
        dependencies = [f"--depends=/lib/{key}@{time}" for key, time in plan["dependencies"].items()]
        with tempfile.NamedTemporaryFile(suffix=".cubin") as image:
            image.write(base64.b64decode(artifacts["binary"]))
            image.flush()
            subprocess.run([PROJECT / "bin/rwkernelcuda", "publish", options.source,
                            "--arch=" + artifacts["architecture"], *dependencies, entry, "--cubin=" + image.name],
                           check=True)
        return
    actual = base64.b64decode(artifacts["actual"])
    require(actual == expected, "CUDA output differs from KVLang")
    prefix = options.output / options.function
    prefix.parent.mkdir(parents=True, exist_ok=True)
    prefix.with_suffix(".tir").write_text(artifacts["schedule"] + "\n")
    prefix.with_suffix(".cu").write_text(artifacts["source"])
    prefix.with_suffix(".cubin").write_bytes(base64.b64decode(artifacts["binary"]))
    print(artifacts["device"], artifacts["architecture"], prefix)
    print(f"{len(plan['operations'])} arithmetic operations, {plan['length']} bitwise matches")


if __name__ == "__main__":
    try:
        main()
    except ValueError as error:
        sys.exit(f"error: {error}")
