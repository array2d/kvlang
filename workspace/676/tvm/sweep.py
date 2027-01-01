import argparse
import base64
import ctypes
import errno
import inspect
import json
import math
import random
import re
import shlex
import struct
import subprocess
import tempfile
from contextlib import contextmanager
from ctypes import POINTER, byref, c_char_p, c_int, c_uint, c_uint64, c_void_p
from pathlib import Path

from compile import CONDITIONAL_WRITE, PROJECT, bind, library, read_function, require


SOURCE = Path(__file__).with_name("kernels.kv")
READ_WRITE = 2
FORMATS = {"bool": "?", "int8": "b", "int16": "h", "int32": "i", "int64": "q", "uint8": "B",
           "uint16": "H", "uint32": "I", "uint64": "Q", "float16": "e", "bfloat16": "H",
           "float32": "f", "float64": "d"}


@contextmanager
def layout(source):
    module = library("kvlanglayout")
    publish = bind(module, "kvlangLayoutCode", c_int, c_char_p, c_char_p, c_char_p,
                   c_uint, c_char_p, c_uint)
    open_library = bind(module, "kvlangLayoutOpenLibrary", c_void_p, c_char_p, POINTER(c_void_p))
    close = bind(module, "kvlangLayoutCloseLibrary", None, c_void_p)
    with tempfile.TemporaryDirectory() as directory:
        connection = "shm://" + directory + "/library"
        subprocess.run([PROJECT / "bin/rwkernellayout", connection, "clang",
                        *sorted((PROJECT / "rwkernel").rglob("_*.c"))],
                       check=True, stdout=subprocess.DEVNULL)
        error = ctypes.create_string_buffer(4096)
        entry = ctypes.create_string_buffer(4096)
        status = publish(source.encode(), connection.encode(), entry, len(entry), error, len(error))
        require(status == 0, error.value.decode())
        space = c_void_p()
        handle = open_library(connection.encode(), byref(space))
        require(handle, connection)
        try:
            yield handle, space, connection
        finally:
            close(handle)


def storage_type(kind):
    match = re.fullmatch(r"(?:\[([0-9,]+)\])?(\w+)", kind)
    require(match and match[2] in FORMATS, kind)
    shape = list(map(int, match[1].split(","))) if match[1] else []
    return shape, match[2]


def parameters_for(slots, dynamic):
    result = {}
    for column in sorted(slots, key=lambda number: (number > 0, abs(number))):
        name, kind, flags = slots[column]
        kind = kind.replace("[+]", f"[{dynamic}]")
        require(flags & 4, kind)
        shape, element = storage_type(kind)
        result[f"*[0,{column}]"] = dict(name=name, kind=kind, shape=shape, element=element,
            width=struct.calcsize(FORMATS[element]), input=column < 0 or bool(flags & READ_WRITE), output=column > 0,
            symbol=("read" if column < 0 else "write") + str(abs(column)).zfill(2) + "_" + name)
    return result


def initial_values(parameter, generator):
    name = parameter["name"]
    length = math.prod(parameter["shape"])
    if name == "numerators":
        return [0.0, -0.0, 2.0, -1.0, 16777216.0, -16777216.0, 1.0, 1.0 + 2**-23, 1e-40, 1e28, 0.25] + [i / 32 for i in range(-60, 60)]
    if name == "denominators":
        return [1.0, -1.0, 2.0, -3.0, 1.0, 3.0, 7.0, 1.0 - 2**-23, 1.0, -15.0, 0.25] + [i % 11 - 5 or 0.5 for i in range(-60, 60)]
    if "test" in parameter:
        return parameter["test"]
    bits = 1 if parameter["element"] == "bool" else 8 * parameter["width"]
    def raw():
        return generator.getrandbits(bits)

    samples = {
        "pattern": raw,
        "bfloat16": lambda: generator.choice((0, 0x3f00, 0x3f80, 0xc000, 0x4040)),
        "bool": raw,
        "uint8": raw,
        "int64": lambda: generator.randint(-16, 16),
        "float32": lambda: generator.randint(-48, 48) / 16,
        "float64": lambda: generator.randint(-48, 48) / 16,
        "wordsingle": lambda: struct.unpack("<I", struct.pack("<f", generator.uniform(-32, 32)))[0],
        "wordbrain": raw,
        "codes": lambda: generator.choice((0, 128, 1, 7, 8, 56, 126, 129, 135, 184, 254)),
        "exponents": iter((126, 129, 127, 125)).__next__,
        "lengths": lambda: generator.randint(1, 160),
        "coefficients": lambda: generator.randint(-1, 1),
        "features": lambda: generator.randint(-2, 2) / 2,
        "exponentsmatrix": lambda: generator.randrange(125, 130),
        "tables": lambda: generator.randrange(3),
        "gates": lambda: generator.uniform(-13, 13),
        "scalar": lambda: 1.25,
        "positive": lambda: generator.randint(1, 32) / 16,
        "selected": lambda: generator.randrange(7),
        "levels": ((6 if lane == 0 else generator.randint(-24, 24) / 4) * 2.0 ** (group - 1)
                   for group in range(4) for lane in range(32)).__next__,
        "routingexperts": (0 if item % 2 == 0 else generator.randrange(1, 8) for item in range(42)).__next__,
        "experts": lambda: generator.randrange(8),
        "embeddingindices": iter((0, -1, 7, -2, -5, 1, 6)).__next__,
        "indices": lambda: generator.randrange(8),
        "counts": lambda: generator.randrange(193),
        "decisions": lambda: generator.randrange(3),
        "uniforms": generator.random,
        "normals": lambda: generator.gauss(0, 1),
        "factor": lambda: 3,
        "predictions": iter((1, 2, 3, 4, 5, 6, 7, 0)).__next__,
        "sequence": iter((1, 2, 3, 0, 0, 0, 0, 0)).__next__,
        "seedtoken": lambda: 3,
        "edges": lambda: generator.randrange(3),
        "states": lambda: generator.randrange(3),
        "distances": lambda: generator.randrange(8),
        "sortedpairs": (value for row in range(8) for value in sorted(
            (generator.randint(-8, 8) / 4 for column in range(4)), reverse=True)).__next__,
        "sortedscores": (value for row in range(4) for value in sorted(
            (generator.randint(-8, 8) / 4 for column in range(8)), reverse=True)).__next__,
        "layer": lambda: 18,
        "position": lambda: 2,
        "keep": lambda: 3,
        "progress": iter((0, -1, 1, 2)).__next__,
        "limits": iter((4, 0, 2, 8)).__next__,
        "low": lambda: -2.0,
        "span": lambda: 4.0,
        "mean": lambda: 0.5,
        "deviation": lambda: 1.25,
        "mask": iter(position % 2 for position in range(length)).__next__,
    }
    sample = samples[name if name in samples else parameter["element"]]
    return [sample() for _ in range(length)]


def reference(space, connection, name, parameters, seed, fresh=False, absent=()):
    storage = library("kvspace")
    create = bind(library("kvlang_xvalue"), "kvlangXvalueNewT", c_void_p,
                  c_void_p, c_char_p, c_char_p, c_uint, c_char_p)
    resolve = bind(storage, "kvspaceResolveOffset", c_int, c_void_p, c_char_p,
                   c_uint64, c_void_p, c_int, POINTER(c_uint64))
    address = bind(storage, "kvspaceXvalueInProcessAddress", c_void_p, c_void_p)
    generator = random.Random(seed)
    arguments = [PROJECT / "bin/kvlang", "call", connection, "/lib/" + name]
    expected = {}
    for parameter in parameters.values():
        key = f"/{name}_{parameter['symbol']}_{seed}"
        direction = "--write=" if parameter["output"] else "--read="
        arguments.append(direction + key)
        parameter["key"] = key
        if parameter["input"] or not fresh:
            if parameter["input"]:
                values = initial_values(parameter, generator)
                if parameter["name"] == "pattern" or parameter["element"] == "bfloat16":
                    data = b"".join(number.to_bytes(parameter["width"], "little") for number in values)
                else:
                    data = struct.pack(f"<{len(values)}{FORMATS[parameter['element']]}", *values)
            else:
                data = bytes([1 if parameter["element"] == "bool" else 0x3F]) * (math.prod(parameter["shape"]) * parameter["width"])
            require(create(space, key.encode(), data, len(data), parameter["kind"].encode()), key)
            parameter["data"] = base64.b64encode(data).decode()
    run = subprocess.run(arguments, capture_output=True, text=True, timeout=90)
    require(run.returncode == 0, f"{name} {run.stderr[:900]}")
    for parameter in parameters.values():
        key = parameter.pop("key").encode()
        offset = c_uint64()
        status = resolve(space, key, len(key), None, 4, byref(offset))
        if parameter["name"] in absent:
            require(status == -errno.ENOENT, key)
            continue
        require(status == 0, key)
        wire = address(space) + offset.value
        size = parameter["width"] * math.prod(parameter["shape"])
        require(c_uint64.from_address(wire).value == size, key)
        data = ctypes.string_at(wire + 16, size)
        if parameter["output"]:
            expected[parameter["name"]] = data
        else:
            require(data == base64.b64decode(parameter["data"]), key)
    return expected


def structure(instructions):
    rows = {index: (operation, reads, writes)
            for index, (operation, reads, writes, call) in enumerate(instructions, 1) if not call}
    require(len(rows) == len(instructions), "the sweep requires self-contained functions")
    edges = {}
    for index, (operation, reads, writes) in rows.items():
        edges[index] = {"_return": (), "_goto": reads, "_branch": reads[1:]}.get(operation, (index + 1,))
    after = {index: set(rows) if edges[index] else {index} for index in rows}
    while True:
        previous = after.copy()
        for index in reversed(rows):
            if edges[index]:
                after[index] = {index} | set.intersection(*(after[target] for target in edges[index]))
        if previous == after:
            break

    loops = {}
    for start, (operation, reads, writes) in rows.items():
        if operation != "_copy" or reads != (0,) or rows[start + 1][0] != "_goto":
            continue
        header, = edges[start + 1]
        variable, = writes
        test, operands, condition = rows[header]
        if test != "_lt" or operands[0] != variable:
            continue
        require(rows[header + 1][0] == "_branch" and rows[header + 1][1][0] == condition[0], header)
        enter, leave = edges[header + 1]
        back, = [site for site in rows if edges[site] == (header,) and site != start + 1]
        increment, arguments, temporary = rows[back - 2]
        counted = increment == "_add" and arguments == (variable, 1) and rows[back - 1] == ("_copy", temporary, writes)
        require(rows[back - 1][2] == writes, f"loop does not update {variable}")
        loops[start] = ("loop" if counted else "while"), operands, enter, back - 2 * counted, leave

    visited = set()

    def region(index, stop):
        result = []
        while index != stop:
            require(index not in visited, f"unstructured jump to {index}")
            visited.add(index)
            operation, reads, writes = rows[index]
            if index in loops:
                kind, operands, enter, end, index = loops[index]
                if kind == "while":
                    result.append((operation, reads, writes))
                result.append((kind, operands, region(enter, end)))
            elif operation == "_branch":
                positive, negative = edges[index]
                index = max(after[index] - {index}, key=lambda member: len(after[member]))
                result.append(("if", reads[0], (region(positive, index), region(negative, index))))
            elif operation == "_goto":
                index, = reads
            elif operation == "_return":
                require(stop is None, "early return")
                break
            else:
                result.append(rows[index])
                index += 1
        return result

    return region(1, None)


def independent_axes(body, parameters):
    prefix = []
    sizes = {}
    while body and body[0][0] == "ndarray/_numel":
        instruction, *body = body
        prefix.append(instruction)
        sizes[instruction[2][0]] = math.prod(parameters[instruction[1][0]]["shape"])

    def independent(nodes, variable, dimension):
        for operation, reads, writes in nodes:
            if operation == "while":
                return False
            if operation == "loop":
                if not independent(writes, variable, dimension):
                    return False
            elif operation == "if":
                if not all(independent(branch, variable, dimension) for branch in writes):
                    return False
            elif operation == "ndarray/_set":
                if writes[0] in parameters and reads[:-1][dimension:dimension + 1] != (variable,):
                    return False
            elif writes[0] in parameters or writes[0] == variable:
                return False
            elif operation == "ndarray/_at" and reads[0] in parameters and parameters[reads[0]]["output"]:
                if reads[dimension + 1:dimension + 2] != (variable,):
                    return False
        return True

    axes = []
    while len(body) == 1 and body[0][0] == "loop":
        _, (variable, limit), nested = body[0]
        extent = sizes.get(limit, limit)
        if type(extent) is not int or not independent(nested, variable, len(axes)):
            break
        axes.append((variable, extent))
        body = nested
    return axes, prefix, body

INFIX = {"_add": "+", "_sub": "-", "_mul": "*", "_lt": "<", "_gt": ">",
         "_ge": ">=", "_le": "<=", "_eq": "==", "_neq": "!=", "_bitxor": "^",
         "_bitand": "&", "_bitor": "|", "_shl": "<<", "_shr": ">>"}
INTRINSICS = {"_sqrt": "sqrt", "_pow": "pow", "_log": "log", "_exp": "exp", "_min": "min",
              "_max": "max", "_mod": "truncmod", "_div": "Div", "math/_sin": "sin",
              "math/_cos": "cos", "math/_tan": "tan", "math/_floor": "floor", "math/_ceil": "ceil", "math/_log2": "log2"}


def lower(name, instructions, parameters, arrays):
    buffers = parameters.copy()
    for variable, kind in arrays.items():
        shape, element = storage_type(kind)
        buffers[variable] = dict(shape=shape, element=element, symbol="local_" + variable)
    axes, prefix, body = independent_axes(structure(instructions), parameters)
    count = math.prod(size for _, size in axes)
    threads = 128 if axes else 1
    blocks = (count + threads - 1) // threads
    signature = [f"{slot['symbol']}: T.Buffer({tuple(slot['shape'] or [1])}, '{slot['element']}')"
                 for slot in parameters.values()]
    lines = ["@T.prim_func(s_tir=True)", f"def {name}({', '.join(signature)}):",
             '    T.func_attr({"tirx.noalias": True})',
             f'    for group in T.thread_binding({blocks}, thread="blockIdx.x"):',
             f'        for lane in T.thread_binding({threads}, thread="threadIdx.x"):']

    def scalar(value):
        if isinstance(value, tuple):
            return f"T.{value[0]}({value[1]})"
        if isinstance(value, int):
            return f"T.int64({value})"
        if isinstance(value, float):
            bits, = struct.unpack("<q", struct.pack("<d", value))
            return f"T.call_pure_extern('float64', '__longlong_as_double', T.int64({bits}))"
        if value in parameters:
            require(not parameters[value]["shape"], f"expected scalar {value}")
            return parameters[value]["symbol"] + "[0]"
        return "local_" + value

    def address(slot, indices):
        parameter = buffers[slot]
        require(len(parameter["shape"]) == len(indices), f"rank mismatch at {slot}")
        return parameter["symbol"] + "[" + ", ".join(map(scalar, indices)) + "]"

    def expression(operation, reads):
        if operation == "cuda/_clock64":
            return 'T.call_extern("int64", "clock64")'
        if operation == "ndarray/_numel":
            return scalar(math.prod(buffers[reads[0]]["shape"]))
        if operation == "ndarray/_at":
            return address(reads[0], reads[1:])
        values = list(map(scalar, reads))
        if operation in INFIX:
            return f"{values[0]} {INFIX[operation]} {values[1]}"
        if operation in ("_int64", "_float64"):
            return f"T.Cast('{operation[1:]}', {values[0]})"
        if operation in ("_copy", "_neg", "_not"):
            return {"_copy": "", "_neg": "-", "_not": "not "}[operation] + values[0]
        return f"T.{INTRINSICS[operation]}({', '.join(values)})"

    def emit(nodes, indent):
        for operation, reads, writes in nodes:
            if operation == "loop":
                lines.append(indent + f"for {scalar(reads[0])} in T.serial({scalar(reads[1])}):")
                emit(writes, indent + "    ")
            elif operation == "while":
                lines.append(indent + f"while {scalar(reads[0])} < {scalar(reads[1])}:")
                emit(writes, indent + "    ")
            elif operation == "if":
                positive, negative = writes
                lines.append(indent + f"if {scalar(reads)}:")
                emit(positive, indent + "    ")
                if negative:
                    lines.append(indent + "else:")
                    emit(negative, indent + "    ")
            elif operation == "ndarray/_fill":
                require(not reads and writes[0] in arrays, "expected zero-initialized local array")
                buffer = buffers[writes[0]]
                symbol, element = buffer["symbol"], buffer["element"]
                shape = tuple(buffer["shape"])
                lines.append(indent + f"{symbol} = T.alloc_buffer({shape}, '{element}', scope='local')")
                indices = ", ".join(f"position{axis}" for axis in range(len(shape)))
                lines.append(indent + f"for {indices} in T.grid{shape}:")
                lines.append(indent + f"    {symbol}[{indices}] = T.{element}(0)")
            elif operation == "ndarray/_set":
                lines.append(indent + address(writes[0], reads[:-1]) + " = " + scalar(reads[-1]))
            else:
                lines.append(indent + scalar(writes[0]) + " = " + expression(operation, reads))

    indent = "            "
    if axes:
        lines.append(indent + f"linear = T.Cast('int64', group * {threads} + lane)")
        lines.append(indent + f"if linear < {count}:")
        indent += "    "
        stride = count
        for variable, size in axes:
            stride //= size
            lines.append(indent + f"{scalar(variable)} = (linear // {stride}) % {size}")
    for instruction in prefix:
        if axes and instruction[2][0] in parameters:
            lines.append(indent + "if linear == 0:")
            emit([instruction], indent + "    ")
        else:
            emit([instruction], indent)
    emit(body, indent)
    return dict(name=name, source="\n".join(lines) + "\n", slots=list(parameters.values()),
                blocks=blocks, threads=threads, parallel=count,
                approximate=any(operation in {"_exp", "_log", "_pow", "math/_cos", "math/_sin", "math/_tan"}
                                for operation, *_ in instructions))

def device_run(plans, controls, external, seed, triton, tilelang, full):
    import base64
    import ctypes
    import math
    import re
    from ctypes import byref, c_void_p
    import numpy
    import tvm
    import tvm_ffi
    from tvm.script import tirx as T
    from tvm.support import nvcc

    device = tvm.cuda()
    architecture = "sm_" + device.compute_version.replace(".", "")
    target = tvm.target.Target({"kind": "cuda", "arch": architecture})
    functions = {plan["name"]: tvm.script.from_source(plan["source"], {"T": T}) for plan in plans}
    images = []

    @tvm_ffi.register_global_func("tvm_callback_cuda_compile", override=True)
    def assemble(source):
        binary = nvcc.compile_cuda(source, target_format="cubin", arch=architecture,
                                   options=["--ftz=false", "--prec-div=true", "--prec-sqrt=true", "--fmad=false"],
                                   compiler="nvcc")
        images.append((source, bytes(binary)))
        return binary

    tvm.compile(tvm.IRModule(functions), target=target)
    (source, binary), = images
    driver = ctypes.CDLL("libcuda.so.1")

    def call(operation, *arguments):
        status = getattr(driver, operation)(*arguments)
        if status:
            raise RuntimeError(f"{operation} returned {status}")

    context, module = c_void_p(), c_void_p()
    call("cuInit", 0)
    call("cuDevicePrimaryCtxRetain", byref(context), 0)
    call("cuCtxSetCurrent", context)
    call("cuModuleLoadData", byref(module), binary)
    guard = bytes([0xA5]) * 1024

    def launch(program, symbol, plan, sequence, narrow=None):
        kernel = c_void_p()
        call("cuModuleGetFunction", byref(kernel), program, symbol.encode())
        pointers = {}
        allocations = []
        conversions = {narrow: "<f4"} if isinstance(narrow, str) else narrow or {}

        def allocate(slot, data):
            padded = guard + data + guard
            pointer = c_void_p()
            call("cuMemAlloc_v2", byref(pointer), len(padded))
            call("cuMemcpyHtoD_v2", pointer, padded, len(padded))
            allocations.append((slot, pointer, padded))
            return c_void_p(pointer.value + len(guard))

        for slot in plan["slots"]:
            if "build" in slot:
                pointers[slot["name"]] = allocate(slot, slot["build"](pointers))
                continue
            size = slot["width"] * math.prod(slot["shape"])
            data = base64.b64decode(slot["data"]) if "data" in slot else bytes(size)
            if slot["name"] in conversions:
                data = numpy.frombuffer(data, dtype=slot["element"]).astype(conversions[slot["name"]]).tobytes()
            pointers[slot["name"]] = allocate(slot, data)

        def argument(item):
            if callable(item):
                item = item(pointers)
            if isinstance(item, bytes):
                return allocate(dict(name="metadata", output=False), item)
            return pointers[item] if isinstance(item, str) else item

        ordered = [argument(item) for item in sequence]
        arguments = (c_void_p * len(ordered))(*(ctypes.addressof(value) for value in ordered))
        call("cuLaunchKernel", kernel, plan["blocks"], plan.get("rows", 1), plan.get("depth", 1), plan["threads"], 1, 1, plan.get("shared", 0), None, arguments, None)
        call("cuCtxSynchronize")
        result_bytes = {}
        for slot, pointer, padded in allocations:
            result = ctypes.create_string_buffer(len(padded))
            call("cuMemcpyDtoH_v2", result, pointer, len(padded))
            call("cuMemFree_v2", pointer)
            data = result.raw
            if not data.startswith(guard) or not data.endswith(guard):
                raise ValueError(f"{symbol} invalid write around {slot['name']}")
            if slot["output"]:
                body = data[len(guard):-len(guard)]
                if slot["name"] in conversions:
                    body = numpy.frombuffer(body, dtype=conversions[slot["name"]]).astype(slot["element"]).tobytes()
                result_bytes[slot["name"]] = base64.b64encode(body).decode()
            elif data != padded:
                raise ValueError(f"{symbol} changed input {slot['name']}")
        return result_bytes

    outputs = {}
    for plan in plans:
        name = plan["name"]
        symbol = name + "_kernel"
        slots = plan["slots"]
        prototype = re.search(rf"\b{symbol}\(([^)]*)\)\s*\{{", source)[1]
        order = [parameter.split()[-1].removesuffix("_ptr") for parameter in prototype.split(",")]
        if order != [slot["symbol"] for slot in slots]:
            raise ValueError(f"{name} unexpected CUDA parameter order {order}")
        outputs[name] = launch(module, symbol, plan, [slot["name"] for slot in slots])

    compared = []
    if controls:
        original = c_void_p()
        image = nvcc.compile_cuda(controls, target_format="cubin", arch=architecture, compiler="nvcc")
        call("cuModuleLoadData", byref(original), bytes(image))
        for plan in plans:
            name = plan["name"]
            slots = plan["slots"]
            count = ctypes.c_uint64(math.prod(slots[-1]["shape"]))

            def value(index):
                return ctypes.c_uint64.from_buffer_copy(base64.b64decode(slots[index]["data"]))

            def compare(symbol, sequence, narrow=None):
                if launch(original, symbol, plan, sequence, narrow) != outputs[name]:
                    raise ValueError(f"{name} disagrees with {symbol}")
                compared.append(symbol)

            if name == "addwords":
                for entry in ("_add", "_sum"):
                    compare(entry, ["words", "sums", count])
            if name == "fillfour":
                compare("_fill4", [value(index) for index in range(4)] + ["values"])
            if name == "dotfour":
                compare("_dot4", ["left", "right", "product"])
            if name == "activate":
                compare("_relu", ["values", count])
            if name == "prepare":
                compare("_prepare", ["source", count, "mask"], "source")
            if name == "scalemask":
                length = ctypes.c_uint64(math.prod(slots[0]["shape"]))
                compare("_scale", ["source", length, value(1), "result", length, "mask", "length"], "result")
        call("cuModuleUnload", original)
    observations = []

    def verify_gradients(plan):
        slots = {slot["name"]: slot for slot in plan["slots"]}
        name = plan["name"]

        def values(encoded):
            return numpy.frombuffer(base64.b64decode(encoded), dtype="<f8")

        maximum = 0.0
        count = 0
        epsilon = 2.0 ** -16
        for output, variable in (("derivative", "values"), ("gategradient", "gates"), ("contributions", "weight")):
            if output not in slots:
                continue
            slot = slots[variable]
            vector = values(slot["data"])
            derivative = values(outputs[name][output]).reshape(-1, vector.size).sum(axis=0)
            for index, gradient in enumerate(derivative):
                def perturb(change):
                    adjusted = vector.copy()
                    adjusted[index] += change
                    test = dict(slot, data=base64.b64encode(adjusted.tobytes()).decode())
                    changed = dict(plan, slots=[test if item is slot else item for item in plan["slots"]])
                    return values(launch(module, name + "_kernel", changed, slots)["result"])

                difference = perturb(epsilon) - perturb(-epsilon)
                estimate = numpy.dot(difference, values(slots["upstream"]["data"])) / (2 * epsilon)
                error = abs(gradient - estimate)
                if not error < 1e-8:
                    raise ValueError(f"{name} gradient {variable}[{index}] {gradient} != {estimate}")
                maximum = max(maximum, error)
                count += 1
        observations.append(f"{name} finite differences {count} max {maximum}")

    for plan in plans:
        if "derivative" in outputs[plan["name"]]:
            verify_gradients(plan)
    if external:
        check_external(call, launch, plans, outputs, module, external, seed, compared, observations)
    if tilelang:
        check_tilelang(tilelang, call, launch, plans, outputs, observations, full)
    if triton:
        check_triton(triton, plans, outputs, observations)
    call("cuModuleUnload", module)
    call("cuDevicePrimaryCtxRelease_v2", 0)
    return dict(device=device.device_name, architecture=architecture, version=tvm.__version__,
                source=source, binary=base64.b64encode(binary).decode(), outputs=outputs,
                compared=compared, observations=observations)

def check_inference(functions, launch, plans, outputs, compared, module):
    import base64
    import struct
    from ctypes import c_double, c_int, c_uint64, c_void_p
    import numpy

    def execute(key, grid, arguments, arrays, *targets):
        def binding(name, value):
            build = value if callable(value) else lambda pointers: value.tobytes()
            return dict(name=name, output=name in targets, build=build)

        configuration = dict(blocks=grid[0], rows=grid[1], threads=grid[2],
                             slots=[binding(name, value) for name, value in arrays.items()])
        raw = launch(*functions[key], configuration, arguments)
        return tuple(numpy.frombuffer(base64.b64decode(raw[name]), dtype=arrays[name].dtype).reshape(arrays[name].shape)
                     for name in targets)

    def floats(bits):
        return (bits.astype("<u4") << 16).view("<f4")

    def brain(values):
        return (values.astype("<f4").view("<u4") >> 16).astype("<u2")

    def data(slot, encoded):
        element = "<u2" if slot["element"] == "bfloat16" else slot["element"]
        return numpy.frombuffer(base64.b64decode(encoded), dtype=element).reshape(slot["shape"])

    def check(key, computed, expected):
        numpy.testing.assert_array_equal(computed, expected, err_msg=key)
        compared.append(key)

    def dispatch(name, inputs, wanted):
        operation = {"resetcounts": "reset", "ordinals": "count", "prefix": "scan", "emitrecords": "emit"}[name]
        key = "sharded_dispatch::" + operation
        workspace = numpy.zeros(9226 + 768, "<i4")
        counts = workspace[:3072].reshape(8, 384)
        starts = workspace[3082:9226].reshape(8, 384, 2)
        routes = numpy.zeros((768, 2), "<f4")
        arrays = dict(workspace=workspace, routes=routes, placement=numpy.zeros((384, 8), "<u8"),
                      records=numpy.zeros((8, 16384), "<u8"), endpoints=numpy.zeros((128, 16), "<u8"),
                      outputs=numpy.zeros((128, 7), "<u8"), statistics=numpy.zeros((8, 2), "<i4"))

        def schedule(pointers):
            locations = []
            for rank in range(8):
                locations.extend((pointers["records"].value + rank * 131072, 0, pointers["endpoints"].value, 0, 0, 0))
            locations.extend(pointers[value].value for value in ("routes", "placement", "outputs", "statistics", "workspace"))
            return (c_uint64 * 54)(*locations, 128)

        grid = {"reset": (8, 1, 384), "count": (1, 1, 128), "scan": (8, 1, 384), "emit": (3, 1, 256)}
        if operation == "reset":
            workspace.fill(-1)
        if operation == "scan":
            counts[:5, :37] = inputs[0]
        if operation in ("count", "emit"):
            routes[:, 0] = 100
            routes[:37, 0] = inputs[0]
        if operation == "emit":
            routes[:37, 1] = inputs[1]
            for index, expert in enumerate(routes[:, 0].astype(int)):
                workspace[9226 + index] = counts[0, expert]
                counts[0, expert] += 1
            starts[0, 1:, 0] = numpy.cumsum(counts[0, :-1])
            starts[0, 1:, 1] = numpy.cumsum((counts[0, :-1] + 63) // 64)
        actual, records, statistics, _, _ = execute(key, grid[operation], [schedule], arrays,
                                                   "workspace", "records", "statistics", "endpoints", "outputs")
        if operation == "reset":
            numpy.testing.assert_array_equal(actual[:3081], 0)
            numpy.testing.assert_array_equal(actual[3072:3080], wanted[1])
            check(key, actual[:3072].reshape(8, 384)[:, :37], wanted[0])
        if operation == "count":
            numpy.testing.assert_array_equal(actual[:384], numpy.bincount(routes[:, 0].astype(int), minlength=384))
            numpy.testing.assert_array_equal(actual[3072:3080], [128] + [0] * 7)
            for expert in range(8):
                selected = inputs[0] == expert
                numpy.testing.assert_array_equal(numpy.sort(actual[9226:9263][selected]), wanted[0][selected])
            compared.append(key)
        if operation == "scan":
            numpy.testing.assert_array_equal(statistics[:, 0], counts.sum(axis=1))
            check(key, actual[3082:9226].reshape(8, 384, 2)[:5, :37], numpy.stack(wanted, axis=2))
        if operation == "emit":
            items = records[0, 3:114].reshape(37, 3)
            numpy.testing.assert_array_equal(items[:, 1], wanted[0] // 6)
            check(key, items[:, 2].astype("<u4").view("<f4"), wanted[1])

    for plan in plans:
        name, slots = plan["name"], plan["slots"]
        if name not in ("draw", "roundbrain", "expandbrain", "decodeblocks", "quantizeblocks", "histogram",
                        "sumsquares", "history", "stageindex", "collapse", "broadcastlatent", "scatterroutes",
                        "gatherstripes", "combine", "projectpacked", "cachekeys", "resetcounts", "ordinals", "prefix", "emitrecords"):
            continue
        inputs = [data(slot, slot["data"]) for slot in slots if slot["input"]]
        wanted = [data(slot, outputs[name][slot["name"]]) for slot in slots if slot["output"]]
        if name in ("resetcounts", "ordinals", "prefix", "emitrecords"):
            dispatch(name, inputs, wanted)
            continue
        first = inputs[0]
        result = wanted[0]
        if name == "draw":
            key = "prefix_sampling::draw"
            tokens, = execute(key, (4, 1, 512), ["logits", c_int(9), (c_double * 64)(*inputs[1]), "tokens"],
                              dict(logits=first.astype("<f4"), tokens=numpy.zeros(4, "<u4")), "tokens")
            check(key, tokens, result)
        if name == "roundbrain":
            key = "bf16_input"
            bits, = execute(key, (1, 1, 131), ["source", "bits"],
                            dict(source=first, bits=numpy.zeros(131, "<u2")), "bits")
            check(key, bits, result)
        if name == "expandbrain":
            key = "bf16_output"
            initial = numpy.full((5, 11), 0x3f3f3f3f if "data" in slots[-1] else 0, "<u4")
            bits, = execute(key, (1, 1, 35), ["source", "bits", c_int(7), c_int(11)],
                            dict(source=first, bits=initial), "bits")
            check(key, bits, result.astype("<u4"))
        if name == "decodeblocks":
            arrays = dict(codes=first, scales=inputs[1], bits=numpy.zeros(128, "<u2"))
            key = "unpack_mxfp8"
            bits, = execute(key, (1, 1, 128), ["codes", "scales", "bits", c_int(128)], arrays, "bits")
            check(key, floats(bits), result)
            key = "quantize_mapped_engram<true>"
            bits, = execute(key, (1, 1, 32), ["codes", "scales", "bits"], arrays, "bits")
            check(key, floats(bits), result)
        if name == "quantizeblocks":
            key = "pack_activations<false>"
            bits, = execute(key, (1, 1, 32), ["source", c_void_p(), "bits"],
                            dict(source=first.astype("<f4"), bits=numpy.zeros((4, 32), "<u2")), "bits")
            check(key, floats(bits), result)
        if name == "histogram":
            key = "route_counts"
            totals = numpy.zeros(385, "<i4")
            totals[:8], totals[-1] = inputs[1], 1
            routes = numpy.zeros((len(first), 2), "<f4")
            routes[:, 0] = first
            actual = execute(key, (1, 1, 384), ["routes", "totals", "report", c_int(len(first))],
                             dict(routes=routes, totals=totals, report=numpy.zeros(384, "<i4")), "totals", "report")
            check(key, numpy.stack([item[:8] for item in actual]), numpy.stack(wanted))
            numpy.testing.assert_array_equal(actual[0][8:-1], 0)
            numpy.testing.assert_array_equal(actual[1][8:], 0)
        if name == "sumsquares":
            key = "ordered_rms"
            source = numpy.zeros((24, 20480), "<f4")
            source[:17, :13] = first
            sums, = execute(key, (1, 1, 96), ["source", "sums"], dict(source=source, sums=numpy.zeros(24, "<f4")), "sums")
            check(key, sums, numpy.pad(result, (0, 7)))
        if name == "history":
            key = "local_history"
            def records(pointers):
                return b"".join(struct.pack("<QQ", pointers["pages"].value + 16 * row, length - 1)
                                for row, length in enumerate(first))
            history = numpy.full((7, 641), 0x3f3f3f3f3f3f3f3f if "data" in slots[-1] else 0, "<i8")
            actual, = execute(key, (1, 7, 128), [records, c_void_p(), "history", c_int(0), c_int(0), c_int(1), c_int(-1)],
                              dict(pages=inputs[1], history=history), "history")
            check(key, actual[:, :129], result)
        if name == "collapse":
            key = "collapse_selected"
            hidden = numpy.zeros((7, 4, 5120), "<f4")
            factors = numpy.zeros((7, 24), "<f4")
            hidden[:, :, :13], factors[:, :4] = first, inputs[1]
            def sources(pointers):
                return (c_uint64 * 16)(*([pointers["hidden"].value] * 8 + [pointers["factors"].value] * 8))
            actual, = execute(key, (20, 5, 256), [sources, "indices", "result", c_int(7)],
                              dict(hidden=hidden, factors=factors, indices=inputs[2].astype("<i4"),
                                   result=numpy.zeros((5, 5120), "<f4")), "result")
            check(key, actual[:, :13], result)
        if name == "combine":
            key = "combine_bf16_rows"
            shared = numpy.zeros((7, 640), "<f4")
            partial = numpy.zeros((7, 6, 640), "<u2")
            shared[:, :5], partial[:, :, :5] = first, brain(inputs[1])
            def records(pointers):
                locations = numpy.zeros((7, 7), "<u8")
                locations[:, 0] = pointers["shared"].value + numpy.arange(7) * 640 * 4
                locations[:, 1:] = pointers["partial"].value + numpy.arange(42).reshape(7, 6) * 640 * 2 + inputs[2]
                return locations.tobytes()
            actual, = execute(key, (7, 1, 160), [records, "result", c_int(0)],
                              dict(shared=shared, partial=partial, result=numpy.zeros((7, 5120), "<f4")), "result")
            check(key, actual[:, :5], result)
        if name == "projectpacked":
            key = "grouped_mxfp4::project<false>"
            activations = numpy.zeros((3, 5120), "<u2")
            activations[:, :32] = brain(first)
            matrix = numpy.zeros(2304 * 2560 + 32 * 160, "uint8")
            matrix[:32 * 2560].reshape(32, 2560)[:, :16] = inputs[1]
            matrix[2304 * 2560:].reshape(32, 160)[:, 0] = inputs[2]
            def records(pointers):
                return struct.pack("<12Q", 3, 0, 0, *(value for row in range(3)
                                   for value in (pointers["matrix"].value, row, 0)))
            actual, = execute(key, (1, 1, 128), [records, "source", "result", c_void_p()],
                              dict(source=activations, matrix=matrix, result=numpy.zeros((3, 2304), "<f4")), "result")
            check(key, actual[:, :32], result)
        if name == "broadcastlatent":
            key = "broadcast_latent<true>"
            def peers(pointers):
                return (c_uint64 * 8)(*(pointers["result"].value + rank * 40 for rank in range(8)))
            actual, = execute(key, (1, 1, 5), ["source", peers],
                              dict(source=numpy.pad(floats(first), (0, 3)), result=numpy.zeros((8, 20), "<u2")), "result")
            check(key, actual[:, :17], result)
        if name == "scatterroutes":
            key = "router_scatter<false, true>"
            def endpoints(pointers):
                locations = numpy.zeros((11, 16), "<u8")
                locations[:, ::2] = numpy.where(inputs[1], pointers["result"].value +
                                                numpy.arange(88).reshape(11, 8) * 10240, 0)
                return locations.tobytes()
            initial = numpy.full((11, 8, 5120), 0x3f3f if "data" in slots[-1] else 0, "<u2")
            actual, = execute(key, (5, 11, 256), ["source", c_void_p(), endpoints],
                              dict(source=numpy.pad(floats(first), ((0, 0), (0, 5113))), result=initial), "result")
            check(key, actual[:, :, :7], result)
        if name == "gatherstripes":
            key = "gather_bf16<true>"
            def peers(pointers):
                return (c_uint64 * 8)(pointers["result"].value)
            gathered = []
            for rank in range(8):
                source = numpy.pad(first[rank], ((0, 0), (0, 1017)))
                actual, = execute(key, (3, 1, 256), ["source", peers, c_int(rank), c_int(3)],
                                  dict(source=source, result=numpy.zeros((3, 8, 1024), "<u2")), "result")
                gathered.append(actual[:, rank, :7])
            check(key, numpy.concatenate(gathered, axis=1), result)
        if name == "stageindex":
            key = "stage_index<128, 1>"
            base = []
            def tables(pointers):
                pages = numpy.zeros((3, 384), "<u8")
                pages[:, 256] = pointers["pages"].value
                return pages.tobytes()
            def records(pointers):
                base.append(pointers["result"].value + 9 * 128 * 16)
                entries = numpy.zeros((9, 128, 2), "<u8")
                entries[:, :, 0] = (pointers["tables"].value + first * 384 * 8)[:, None]
                entries[:, :, 1] = (511 + inputs[1])[:, None]
                return entries.tobytes()
            actual, segments = execute(key, (1, 9, 256), [records, "result", "segments", c_int(0), c_int(1)],
                        dict(pages=numpy.arange(672 * 17, dtype="<u4"), tables=tables,
                             result=numpy.zeros(9 * (128 * 2 + 384), "<u8"),
                             segments=numpy.zeros((9, 32768 * 17), "<u4")), "result", "segments")
            addresses = actual[:9 * 128 * 2].reshape(9, 128, 2)[:, -1, 0]
            check(key, addresses, base[0] + result * 384 * 8)
            for owner in set(result):
                count = (512 + inputs[1][owner]) * 17
                numpy.testing.assert_array_equal(segments[owner, :count], numpy.arange(count))
        if name == "cachekeys":
            key = "packed_mla::cache_keys"
            vectors = numpy.where(first < 0, -1.0, 1.0)
            paired = [vectors, numpy.ones(8), numpy.zeros((7, 4)), numpy.zeros((7, 8))]
            replay = [dict(slot, data=base64.b64encode(array.tobytes()).decode())
                      for slot, array in zip(slots, paired, strict=True)]
            encoded = launch(module, "cachekeys_kernel", dict(plan, slots=replay), [slot["name"] for slot in slots])
            def tables(pointers):
                table = numpy.zeros((8, 384), "<u8")
                table[0, 0] = pointers["result"].value
                return table.tobytes()
            def records(pointers):
                return b"".join(struct.pack("<QQ", pointers["tables"].value, row) for row in range(7))
            actual, = execute(key, (1, 7, 128), [records, "keys", "gain", "rope", c_void_p(), c_int(0), c_int(1), c_int(0)],
                         dict(keys=numpy.tile(vectors.astype("<f4"), (1, 64)), gain=numpy.ones(512, "<f4"),
                              rope=numpy.tile(numpy.asarray([0, 1], "<f4"), (224, 1)),
                              result=numpy.zeros((7, 512), "<u2"), tables=tables), "result")
            check(key, floats(actual[:, -8:]), data(slots[-1], encoded["result"]))

def check_external(call, launch, plans, outputs, module, directory, seed, compared, observations):
    import base64
    import struct
    import subprocess
    from ctypes import byref, c_bool, c_double, c_float, c_int, c_uint, c_uint64, c_void_p
    from pathlib import Path
    import numpy

    programs = {}
    functions = {}
    for unit in ("elementwise_miaobyte_basic", "elementwise_miaobyte_compare", "elementwise_miaobyte_sin",
                 "elementwise_miaobyte_sqrt", "init_miaobyte", "changeshape_miaobyte", "reduce_miaobyte", "comparison", "inference"):
        root = Path(directory) / unit
        program = c_void_p()
        call("cuModuleLoadData", byref(program), root.with_suffix(".cubin").read_bytes())
        programs[unit] = program
        listing = subprocess.check_output(["cuobjdump", "--dump-elf-symbols", root.with_suffix(".cubin")], text=True)
        symbols = "\n".join(line.split()[-1] for line in listing.splitlines() if "STT_FUNC" in line) + "\n"
        names = subprocess.check_output(["c++filt"], input=symbols, text=True)
        for symbol, description in zip(symbols.splitlines(), names.splitlines(), strict=True):
            key = description.removeprefix("void ").removeprefix("deepx::tensorfunc::").split("(")[0]
            functions[key] = program, symbol

    def integers(*values):
        return struct.pack(f"<{len(values)}i", *values)

    def addresses(*names):
        return lambda pointers: struct.pack(f"<{len(names)}Q", *(pointers[name].value for name in names))

    def single(slot):
        return c_float(c_double.from_buffer_copy(base64.b64decode(slot["data"])).value)

    elementwise = {
        "add": "add", "subtract": "sub", "multiply": "mul", "divide": "div", "reversesubtract": "rsubscalar",
        "reversedivide": "rdivscalar", "maximum": "max", "minimum": "min", "equal": "equal", "unequal": "notequal",
        "less": "less", "greater": "greater", "nearequal": "equal", "farapart": "notequal", "sine": "sin",
        "cosine": "cos", "tangent": "tan", "squareroot": "sqrt", "logarithm": "log", "exponential": "exp",
        "power": "pow", "reversepower": "rpowscalar", "invert": "invert", "invertboolean": "invert",
        "castinteger": "todtype", "widen": "todtype"
    }
    roofline = {"add": "add", "multiplyscalar": "scale", "copyvector": "copy", "constant": "write",
                "triad": "triad", "fourlanes": "read"}
    reductions = {"sumrows": ("sum", 0.0), "productrows": ("prod", 1.0),
                  "maximumrows": ("max", -float("inf")), "minimumrows": ("min", float("inf"))}

    for plan in plans:
        name = plan["name"]
        slots = plan["slots"]
        size = c_int(int(numpy.prod(slots[-1]["shape"])))

        def compare(key, arguments, conversions=None, configuration=plan, expected=outputs[name]):
            result = launch(*functions[key], configuration, arguments, conversions)
            if result != expected:
                raise ValueError(f"{name} disagrees with {key}")
            compared.append(key)

        base = name.removesuffix("scalar")
        if base in elementwise:
            function = elementwise[base] + ("scalar" if name.endswith("scalar") else "")
            arguments = [slot["name"] if slot["shape"] else c_double.from_buffer_copy(base64.b64decode(slot["data"]))
                         for slot in slots[:-1]]
            if name.startswith("reverse"):
                arguments.reverse()
            if base in ("nearequal", "farapart"):
                function += "withepsilon"
                arguments.append(c_float(0.125))
            types = {"invert": "long", "invertboolean": "bool", "castinteger": "double, long",
                     "widen": "float, double"}.get(name, "double")
            if slots[-1]["element"] == "uint8":
                types += ", bool"
            if base in ("maximum", "minimum") or name in ("equal", "nearequal"):
                types += ", 0"
            compare(f"{function}_kernel<{types}>", [*arguments, "result", size])
        if name == "spin":
            for cycles in (0, 4096):
                encoded = base64.b64encode(struct.pack("<q", cycles)).decode()
                replay = dict(plan, slots=[dict(slots[0], data=encoded), *slots[1:]])
                observed = launch(module, "spin_kernel", replay, [slot["name"] for slot in slots])
                native = launch(*functions["spin_kernel"], dict(plan, slots=[slots[-1]]),
                                [c_uint64(cycles), "sink"], {"sink": "<i4"})
                if observed["sink"] != native["sink"]:
                    raise ValueError(f"spin sink differs at {cycles} cycles")
            compared.append("spin_kernel (sink)")
        if name == "selectboolean":
            compare("switch_kernel<double>", [addresses("left", "right"), c_int(2), "truth", "result", size])
        if name == "selectcase":
            def choices(pointers):
                return struct.pack("<3Q", *(pointers["choices"].value + i * size.value * 8 for i in range(3)))
            compare("switch_kernel<double, int>", [choices, c_int(3), "decisions", "result", size], {"decisions": "<i4"})
        if name in ("normal", "uniform", "dropout"):
            key = "kernel_normal<double>" if name == "normal" else "kernel_uniform<double>"
            draw = dict(slots[-1], name="draw")
            stream = launch(*functions[key], dict(plan, slots=[draw]),
                            ["draw", c_float(0), c_float(1), c_uint(seed), size])["draw"]
            draws = numpy.frombuffer(base64.b64decode(stream), dtype="<f8")
            observations.append(f"{name} native draw[0:3] equals draw[128:131] {numpy.array_equal(draws[:3], draws[128:])}")
            inputs = [dict(slots[0], data=stream)]
            arguments = [slots[-1]["name"]]
            if name == "dropout":
                key = "dropout_kernel<double>"
                arguments.append(c_float(0.375))
            else:
                inputs.extend(dict(slot, data=base64.b64encode(struct.pack("<d", value)).decode())
                              for slot, value in zip(slots[1:3], (0, 2), strict=True))
                arguments.extend((c_float(0), c_float(2)))
            replay = launch(module, name + "_kernel", dict(plan, slots=[*inputs, slots[-1]]),
                            [slot["name"] for slot in slots])
            compare(key, [*arguments, c_uint(seed), size], expected=replay)
            compared[-1] = key + " (replay)"
        if name == "constant":
            compare("kernel_constant<double>", ["result", c_double(1.25), size])
        if name == "progression":
            compare("kernel_arange<double>", ["result", single(slots[0]), single(slots[1]), size])
        if name == "copyvector":
            compare("GridStrideLoopCopyKernel<double>", ["values", "result", size])
        if name in roofline:
            arguments = [slot["name"] for slot in slots if slot["shape"]]
            if any(slot["name"] == "scalar" for slot in slots):
                arguments.append(c_float(1.25))
            count = size.value if name == "fourlanes" else size.value // 4
            compare("k_" + roofline[name], [*arguments, c_uint64(count)],
                    {slot["name"]: "<f4" for slot in slots if slot["shape"]})
        if name in ("pixelplanar", "pixelinterleaved"):
            def picture(pointers):
                planar = name == "pixelplanar"
                return (c_uint64 * 6).from_buffer_copy(struct.pack("<QQQ5i4x", pointers["luma"].value,
                    pointers["blue" if planar else "chroma"].value, pointers["red"].value if planar else 0,
                    640, 320 if planar else 640, 2, 0, 0))
            compare("sample", [picture, "result"], {"result": "uint8"}, dict(plan, threads=320, blocks=1))
        shapes = {
            "transpose": ("transpose_kernel<2, double>", ["values", integers(13, 1), "result", integers(11, 1),
                                                         c_int(2), size, integers(1, 0)]),
            "repeat": ("repeat_kernel<2, double>", ["values", integers(5, 1), integers(2, 3), "result",
                                                   integers(15, 1), size, c_int(2)]),
            "gather": ("indexselect_kernel<2, double, long>", ["values", integers(13, 1), c_int(2), "selected",
                                      integers(1), c_int(1), c_int(0), "result", integers(13, 1), c_int(2), size]),
            "broadcast": ("broadcastTo_kernel<2, double>", ["values", integers(1), c_int(1), integers(1, 0),
                                                           "result", integers(13, 1), c_int(2), size]),
            "concatenate": ("concat_kernel<2, double>", [addresses("left", "right"), integers(7, 1, 6, 1), "result",
                                            integers(13, 1), c_int(2), size, c_int(1), c_int(2), integers(7, 6)])
        }
        if name in shapes:
            compare(*shapes[name])
        if name in reductions:
            operation, identity = reductions[name]
            key = f"{operation}_kernel<2, double>"
            initial = base64.b64encode(struct.pack("<d", identity) * size.value).decode()
            configuration = dict(plan, slots=[slots[0], dict(slots[1], data=initial)], threads=128, blocks=2)
            arguments = ["values", integers(13, 1), c_int(2), c_int(221), integers(0, 1),
                         c_bool(False), "result", integers(1), c_int(1)]
            def vector(result):
                return numpy.frombuffer(base64.b64decode(result["result"]), dtype="<f8")

            wanted = vector(outputs[name])
            for trial in range(3):
                parallel = vector(launch(*functions[key], configuration, arguments))
                differences = numpy.count_nonzero(wanted.view("<u8") != parallel.view("<u8"))
                error = numpy.max(numpy.abs(wanted - parallel)).item()
                observations.append(f"{key} parallel trial {trial+1} bit mismatches {differences}/{size.value} max {error}")
            compare(key, arguments, configuration=dict(configuration, threads=1, blocks=1))
            compared[-1] = key + " (serial)"
    check_inference(functions, launch, plans, outputs, compared, module)
    for program in programs.values():
        call("cuModuleUnload", program)

def check_triton(directory, plans, outputs, observations):
    import base64
    import runpy
    from pathlib import Path
    import numpy
    import torch

    operators = {
        "squaregradients": ("root_mean_square_normalization", ("values", "weight", 1e-6)),
        "layergradients": ("layer_normalization", ("values", "weight", "bias", 1e-6)),
        "gatedgradients": ("swish_gated_linear_unit", ("gates", "values")),
        "categoricalloss": ("cross_entropy", ("values", "indices")),
    }
    for plan in plans:
        name = plan["name"]
        if name not in operators and name != "linear":
            continue
        tensors = {}
        for slot in plan["slots"]:
            key = slot["name"]
            encoded = outputs[name][key] if slot["output"] else slot["data"]
            array = numpy.frombuffer(base64.b64decode(encoded), dtype=slot["element"]).reshape(slot["shape"])
            tensors[key] = torch.tensor(array, device="cuda")
        if name == "linear":
            program = runpy.run_path(str(Path(directory) / "deepx-rwkernelcompiler/deepx_op_gpukernelcompiler/kernel_triton.py"))
            left = torch.zeros((64, 32), dtype=torch.float32, device="cuda")
            right = torch.zeros((32, 64), dtype=torch.float32, device="cuda")
            bias = torch.zeros(64, dtype=torch.float32, device="cuda")
            result = torch.empty((64, 64), dtype=torch.float32, device="cuda")
            left[:, :9] = tensors["values"]
            right[:9, :13] = tensors["weights"].T
            bias[:13] = tensors["bias"]
            for code, field in enumerate(("result", "rectified", "gaussian", "swish")):
                program["_kernel"].fn[(1,)](left, right, bias, result, 64, 64, 32,
                                           *left.stride(), *right.stride(), *result.stride(), 64, 64, 32, code)
                expected = tensors[field].half().float().expand(64, 13)
                torch.testing.assert_close(result[:, :13], expected, rtol=0 if code < 2 else 0.001,
                                           atol=0 if code < 2 else 1e-6)
                torch.testing.assert_close(result[:, 13:], torch.zeros_like(result[:, 13:]), rtol=0, atol=0)
                observations.append(f"Triton linear {field} 64 x 13 max {(result[:, :13] - expected).abs().max().item()}")
            continue

        operator, inputs = operators[name]
        reference = [tensors["result"], tensors["derivative"]]
        if name == "gatedgradients":
            reference.insert(1, tensors["gategradient"])
        if "contributions" in tensors:
            reference.append(tensors["contributions"].sum(0))
        if name == "layergradients":
            reference.append(tensors["upstream"].sum(0))
        arguments = [tensors[key] if key == "indices" else tensors[key].float() if isinstance(key, str) else key
                     for key in inputs]
        for version in ("optimized", "triton_baseline"):
            program = runpy.run_path(str(Path(directory) / "kernelagent/kernelagent/training_operators" / operator / (version + ".py")))
            state = program["forward"](*arguments)
            state = state if isinstance(state, tuple) else (state,)
            gradients = program["backward"](*arguments, *state, tensors["upstream"].float())
            maximum = 0.0
            for actual, wanted in zip((state[0], *gradients), reference, strict=True):
                torch.testing.assert_close(actual.double(), wanted, rtol=2e-6, atol=4e-6)
                maximum = max(maximum, (actual.double() - wanted).abs().max().item())
            observations.append(f"Triton {name} {version} outputs {sum(value.numel() for value in reference)} max {maximum}")

def check_tilelang(directory, call, launch, plans, outputs, observations, full):
    import base64
    import ctypes
    import re
    from pathlib import Path
    import numpy

    root = Path(directory)
    program = ctypes.c_void_p()
    call("cuModuleLoadData", ctypes.byref(program), (root / "generated.cubin").read_bytes())
    signatures = {}
    pattern = r'extern "C" __global__ void (?:__launch_bounds__\((\d+), 1\) )?(\w+)_kernel\(([^()]+)\) \{'
    for threads, symbol, declaration in re.findall(pattern, (root / "generated.cu").read_text()):
        parameters = [argument.rsplit(" ", 1) for argument in declaration.split(", ")]
        signatures[symbol] = int(threads or 1), parameters
        address = ctypes.c_void_p()
        call("cuModuleGetFunction", ctypes.byref(address), program, (symbol + "_kernel").encode())
    compared = {}
    scalars = {"int": ctypes.c_int, "float": ctypes.c_float, "double": ctypes.c_double, "uint64_t": ctypes.c_uint64}

    deep_programs = {}
    deep_signatures = {}
    deep_compared = {}
    for group in ("activated", "decoder", "draft", "forward"):
        handle = ctypes.c_void_p()
        call("cuModuleLoadData", ctypes.byref(handle), (root / (group + ".cubin")).read_bytes())
        deep_programs[group] = handle
        pattern = r'extern "C" __global__ void (?:__launch_bounds__\(\d+, 1\) )?_(\w+)\(([^)]+)\)\s*\{'
        for key, declaration in re.findall(pattern, (root / (group + ".cu")).read_text()):
            deep_signatures[group + "." + key] = [
                argument.replace("*", "* ").rsplit(" ", 1) for argument in declaration.split(", ")]
    scalars.update({"long long": ctypes.c_int64, "Positions": ctypes.c_int64,
                    "unsigned long long": ctypes.c_uint64})

    def deep(key, blocks, threads, *arguments, results=1):
        group, symbol = key.split(".")
        parameters = deep_signatures[key]
        targets = ["C"] if group == "activated" else [field for kind, field in parameters[-results:]]
        values = {field: value for (kind, field), value in zip(parameters, arguments, strict=True)}
        result = invoke(deep_programs[group], "_" + symbol, parameters, (blocks, 1, 1), threads,
                        targets, 24576 if group == "activated" else 0, (), values)
        deep_compared.setdefault(key, set()).add(name)
        return result

    def address(field, offset=0):
        return lambda pointers: ctypes.c_uint64(pointers[field].value + offset)

    def run(symbol, grid, targets, shared_bytes=0, storage=(), **values):
        threads, parameters = signatures[symbol]
        result = invoke(program, symbol + "_kernel", parameters, grid, threads, targets, shared_bytes, storage, values)
        compared.setdefault(symbol, set()).add(name)
        return result

    def invoke(handle, symbol, parameters, grid, threads, targets, shared_bytes, storage, values):
        arguments = []
        slots = [dict(name=key, output=key in targets, build=values[key] if callable(values[key]) else lambda pointers, key=key: values[key].tobytes()) for key in storage]
        for kind, field in parameters:
            value = values[field]
            if kind in scalars:
                arguments.append(value if callable(value) else scalars[kind](value))
                continue
            arguments.append(field)
            build = value if callable(value) else lambda pointers, value=value: value.tobytes()
            slots.append(dict(name=field, output=field in targets, build=build))
        configuration = dict(blocks=grid[0], rows=grid[1], depth=grid[2], threads=threads, shared=shared_bytes, slots=slots)
        result = launch(handle, symbol, configuration, arguments)
        return tuple(numpy.frombuffer(base64.b64decode(result[field]), dtype=values[field].dtype).reshape(values[field].shape)
                     for field in targets)

    def page_table(pointers):
        return numpy.array([pointers["page"].value], "<u8").tobytes()

    def records_for(positions, size=3):
        def build(pointers):
            records = numpy.zeros((len(positions), size), "<u8")
            records[:, 0] = pointers["table"].value
            records[:, 1] = positions
            return records.tobytes()
        return build

    def identity(rows):
        rotations = numpy.zeros((rows, 32, 2), "<f4")
        rotations[:, :, 1] = 1
        return rotations

    def packed8(values, scale):
        groups = values.reshape(len(values), -1, 32)
        result = numpy.empty((*groups.shape[:2], 34), "u1")
        result[:, :, :2].view("<f2")[:] = scale
        result[:, :, 2:] = (groups / scale).astype("i1").view("u1")
        return result

    def brain(values):
        return (values.astype("<f4").view("<u4") >> 16).astype("<u2")

    def rounded(values):
        bits = values.astype("<f4").view("<u4")
        return ((bits + 32767 + ((bits >> 16) & 1)) & 0xffff0000).view("<f4")

    def quantized(values):
        groups = rounded(values).reshape(-1, 32).astype("<f8")
        maximum = numpy.maximum(0.0001, numpy.abs(groups).max(1, keepdims=True))
        scale = numpy.exp2(numpy.ceil(numpy.log2(maximum / 448)))
        encoded = groups / scale
        step = numpy.exp2(numpy.floor(numpy.log2(numpy.maximum(numpy.abs(encoded), 1 / 64))) - 3)
        return (numpy.rint(encoded / step) * step * scale).reshape(values.shape)

    def exact(actual, expected):
        numpy.testing.assert_array_equal(actual, expected)

    def close(actual, expected):
        numpy.testing.assert_allclose(actual, expected, rtol=3e-6, atol=4e-6)

    def batch(array, rows):
        return array[numpy.arange(rows) % len(array)]

    for plan in plans:
        name = plan["name"]
        inputs, wanted = {}, {}
        for slot in plan["slots"]:
            key = slot["name"]
            dtype = "<u2" if slot["element"] == "bfloat16" else slot["element"]
            if slot["input"] and "data" in slot:
                inputs[key] = numpy.frombuffer(base64.b64decode(slot["data"]), dtype=dtype).reshape(slot["shape"])
            if slot["output"]:
                wanted[key] = numpy.frombuffer(base64.b64decode(outputs[name][key]), dtype=dtype).reshape(slot["shape"])
        if name == "blockprojection":
            features = inputs["features"].astype("<f4")
            weights = inputs["coefficients"].astype("<f4")
            result = wanted["result"]
            for symbol, (threads, _) in signatures.items():
                fixed = re.fullmatch(r"(mixing|router|vocabulary|vocabulary_partition)_projection_(\d+)_(\d+)", symbol)
                grouped = re.fullmatch(r"project_(?:grouped_float8|narrow)_(\d+)(?:_rows_(\d+))?", symbol)
                dynamic = re.fullmatch(r"(projection(?:_signed8|_float16_e8m7)?|quantized8_(?:scalar|pairs|tensor_core)_float(?:16|32))_(\d+)", symbol)
                if fixed:
                    family, tile, outputs_per_warp = fixed.groups()
                    tile, stripe = int(tile), int(outputs_per_warp) * threads // 32
                    columns = 20480 if family == "mixing" else 5120
                    width = {"mixing": 24, "router": 384, "vocabulary": 129280, "vocabulary_partition": 64}[family]
                    vector = numpy.zeros((tile, columns), "<f4")
                    vector[:, :32] = batch(features, tile)
                    weight = numpy.zeros((stripe, columns), "<f4")
                    weight[:, :32] = weights[:stripe]
                    computed, = run(symbol, (1, 1, 1), ["result"], vector=vector, weight=weight,
                                    result=numpy.zeros((tile, width), "<f4"), blocks=1, stride=width)
                    exact(computed[:, :stripe], batch(result, tile)[:, :stripe])
                    exact(computed[:, stripe:], 0)
                if grouped:
                    tile = int(grouped[1])
                    stripes = 1024 // (threads * int(grouped[2] or 1))
                    vector = numpy.zeros((tile, 256), "<f4")
                    vector[:, :32] = batch(features, tile)
                    codes = numpy.zeros((64, 256), "u1")
                    codes[:, :32] = numpy.choose(weights.astype("i1") + 1, (184, 0, 56))
                    computed, = run(symbol, (2 * stripes, 1, 1), ["result"], vector=vector, weight=codes,
                                    scales=numpy.full((2, 8), 127, "u1"), result=numpy.zeros((tile, 64), "<f4"),
                                    blocks=1, column_blocks=8, groups=1, partitions=1, row_blocks=2)
                    exact(computed, batch(result, tile))
                if dynamic:
                    mode, tile = dynamic[1], int(dynamic[2])
                    activation = "<f2" if mode.startswith("quantized8") else "<f4"
                    output = "<f2" if mode.endswith("_float16") else "<f4"
                    tensor = "tensor_core" in mode
                    pairs = "pairs" in mode
                    rows = 8 if tensor or tile == 4 and not pairs else tile
                    vector = numpy.pad(batch(features, rows), ((0, 0), (0, 32))).astype(activation)
                    weight = numpy.pad(weights, ((0, 0), (0, 32)))
                    codes = packed8(weight, 1.0)
                    grid = (1 if tensor else 16 if pairs else 64, (rows + tile - 1) // tile, 1)
                    computed, = run(symbol, grid, ["result"], (64 + tile) * 64 if tensor else 0,
                                    vector=vector, activation=vector, weight=brain(weight) if "e8m7" in mode else weight,
                                    weight_scales=codes, codes=codes, scales=codes, rows=64, columns=64, batch=rows,
                                    result=numpy.zeros((rows, 64), output))
                    exact(computed, result[:rows])
            copied, = run("vocabulary_input", (1, 1, 1), ["local"], source=features, local=numpy.zeros_like(features), elements=256)
            exact(copied, features)
        if name == "embedding":
            weights = inputs["weights"].astype("<f4")
            for format, storage in (("float32", weights), ("float16_e8m7", brain(weights)), ("quantized8", packed8(weights, 1 / 16))):
                result, = run("embedding_" + format, (1, 7, 1), ["output"], inputs=inputs["embeddingindices"].astype("<i4"),
                              previous=inputs["indices"].astype("<u4"), weight=storage, scales=storage,
                              output=numpy.empty((7, 32), "<f4"), batch=7, capacity=5, columns=32, vocabulary=8)
                exact(result, wanted["result"])
        if name == "greedy":
            scores = inputs["scores"].astype("<f4")
            arguments = dict(logits=scores, tokens=numpy.empty(4, "<u4"), scored=4, vocabulary=8)
            for symbol, fields in (("greedy_tokens", ["tokens"]), ("predict_tokens", ["selected", "tokens"])):
                for result in run(symbol, (4, 1, 1), fields, 256, selected=numpy.empty(4, "<u4"), **arguments):
                    exact(result, wanted["winner"])
            candidates, = run("vocabulary_candidate", (4, 1, 1), ["candidates"], 256,
                              candidates=numpy.empty(4, "<u8"), remaining=8, **arguments)
            exact(8 - candidates.astype("<u4"), wanted["winner"])
            choices = numpy.zeros((8, 4), "<u8")
            choices[3] = candidates
            merged, = run("merge_vocabulary", (1, 1, 1), ["tokens"], candidates=choices,
                          size=8, tokens=arguments["tokens"], scored=4)
            exact(merged, wanted["winner"])
        if name == "rankcandidates":
            scores = inputs["scores"].astype("<f4")
            for row, values in enumerate(scores):
                keys, = run("order_tokens", (1, 1, 1), ["keys"], allowed=numpy.arange(8, dtype="<u8"),
                            constrained=1, logits=values, keys=numpy.empty(8, "<u8"), count=8, vocabulary=8)
                exact(numpy.argsort(keys)[::-1], wanted["order"][row])
            logits = numpy.full((4, 151936), -1000, "<f4")
            logits[:, :8] = scores
            for symbol, groups in (("draft_shortlist", 149), ("draft_merge", 3), ("draft_final", 1)):
                logits, = run(symbol, (groups, 4, 1), ["target"], source=logits, count=4,
                              target=numpy.zeros((4, groups * 16), "<u8"))
                exact(151936 - logits[:, :8].astype("<u4"), wanted["order"])
        if name == "penalize":
            for row, history in enumerate(inputs["indices"]):
                counts = numpy.array([(key, (history[2:] == key).sum()) for key in numpy.unique(history)], "<u4")
                result, = run("penalize_tokens", (1, 1, 1), ["logits"], logits=inputs["scores"][row].astype("<f4"),
                              occurrences=counts, count=len(counts), frequency=0.125, presence=0.25, repetition=1.25, vocabulary=8)
                close(result, wanted["scores"][row])
        if name == "nucleus":
            for row, scores in enumerate(inputs["sortedscores"]):
                keys = numpy.arange(8, 2, -1, dtype="<u8")
                weights, = run("token_weights", (1, 1, 1), ["weights"], keys=keys, logits=scores.astype("<f4"),
                               weights=numpy.empty(6, "<f8"), count=6, cutoff=numpy.log(0.05) * 0.75, temperature=0.75, vocabulary=8)
                cumulative = weights.cumsum()
                close(cumulative, wanted["cumulative"][row, :6])
                result, = run("draw_token", (1, 1, 1), ["result"], cumulative=cumulative, keys=keys,
                              result=numpy.empty(1, "<u4"), count=6, mass=0.9, size=8, uniform=inputs["uniforms"][row])
                exact(result[0], wanted["winner"][row])
        if name == "mixrows":
            source = numpy.zeros((8, 4096), "<f4")
            weights = numpy.zeros((2, 2, 4096), "<f4")
            projection = numpy.zeros((8, 2, 2, 256), "<f4")
            projection[:4, 1, :, :2] = inputs["scales"]
            columns = numpy.array([0, 1, 2, 3, 16, 17, 18, 19])
            source[:4, columns] = inputs["values"]
            weights[1][:, columns] = inputs["shifts"]
            result, = run("convolution", (16, 8, 1), ["result"], source=source, projection=projection,
                          weight=weights, result=numpy.zeros_like(source), side=1)
            exact(result[:4, columns], wanted["result"])
        if name == "choose":
            logits = numpy.full((4, 151936), -1000, "<f4")
            logits[:, :8] = inputs["scores"]
            projected = numpy.zeros((4, 256), "<f4")
            projected[:, :4] = inputs["selection"]
            predecessor = numpy.zeros((16, 256), "<f4")
            successor = numpy.zeros_like(predecessor)
            predecessor[:8, :4], successor[:8, :4] = inputs["tablesbefore"], inputs["tablesafter"]
            keys = numpy.tile(151936 - numpy.arange(16, dtype="<u8"), (4, 1))
            tokens, = run("draft_chain", (1, 1, 1), ["tokens"], keys=keys, logits=logits, predecessor=brain(predecessor),
                          projected=projected, successor=brain(successor), tokens=numpy.empty(4, "<u4"), anchor=3, count=4)
            exact(tokens, wanted["tokens"])
        if name == "squaregradients":
            for mode in ("residual_normalization_float32", "residual_normalization_float16", "capture_residual"):
                capture = mode == "capture_residual"
                dtype = "<f4" if mode.endswith("float32") else "<f2"
                fields = ["output", "features"] if capture else ["output"]
                result, *state = run(mode, (4, 1, 1), fields, 64, hidden=inputs["values"].astype("<f4"),
                                     weight=inputs["weight"].astype("<f4"), residual=numpy.zeros((4, 8), "<f4"),
                                     features=numpy.zeros((4, 5, 8), "<f4"), records=numpy.zeros((4, 3), "<u8"),
                                     output=numpy.empty((4, 8), dtype), accumulate=0, batch=4, columns=8, epsilon=1e-6,
                                     select_rows=0, slot=2)
                close(result, wanted["result"].astype(dtype))
                if capture:
                    exact(state[0][:, 2], inputs["values"])
        if name == "normalizerows":
            for symbol in ("normalize_projection_512", "normalize_projection_1280", "normalize_projection_5120",
                           "normalize_draft", "distribute_queries"):
                width = 5120 if symbol == "normalize_draft" else 1280 if symbol == "distribute_queries" else int(symbol.split("_")[-1])
                values = numpy.tile(inputs["values"], (1, width // 8)).astype("<f4")
                target = "output" if symbol == "normalize_draft" else "values"
                addresses = {"address" if index == 0 else f"address_{index}": 0 for index in range(7)}
                result, = run(symbol, (4, 1, 1), [target], 20480, values=values, output=numpy.zeros_like(values),
                              gain=numpy.tile(inputs["gain"], width // 8).astype("<f4"), ordered=1, batch=4, partitions=1, **addresses)
                expected = numpy.tile(wanted["result"], (1, width // 8))
                exact(result, quantized(expected) if symbol == "distribute_queries" else rounded(expected))
        if name == "gate":
            gate = numpy.minimum(inputs["gates"], 10)
            for mode, dtype in (("float32", "<f4"), ("float16", "<f2")):
                result, = run("silu_multiply_" + mode, (1, 1, 1), ["gate"],
                              gate=gate.astype(dtype), up=inputs["values"].astype(dtype), columns=131)
                if mode == "float32":
                    close(result, wanted["result"])
                else:
                    numpy.testing.assert_allclose(result, wanted["result"], rtol=0.005, atol=0.00005)
            records = numpy.zeros((2, 3), "<u8")
            records[0, 0], records[1, 2] = 1, 0x3f800000
            for symbol in ("shared_activation", "routed_activation_float32"):
                result, = run(symbol, (9, 1, 1), ["result"], gate=numpy.pad(inputs["gates"], (0, 2173)).astype("<f4"),
                              up=numpy.pad(inputs["values"], (0, 2173)).astype("<f4"), result=numpy.empty(2304, "<f4"),
                              records=records, assignments=1)
                exact(result, quantized(numpy.pad(wanted["result"], (0, 2173))))
        if name == "quantizeblocks":
            for symbol, source in (("quantize_activation", inputs["values"].astype("<f4")),
                                   ("quantize_engram", brain(inputs["values"]))):
                result, = run(symbol, (1, 1, 1), ["result"], source=source, result=numpy.empty((4, 32), "<f4"), columns=128)
                exact(result, wanted["result"])
        if name == "sumsquares":
            hidden = numpy.zeros((17, 20480), "<f4")
            hidden[:, :13] = inputs["values"]
            result, = run("mixing_squared_norm", (17, 1, 1), ["norms"], 20480, hidden=hidden,
                          norms=numpy.empty(17, "<f4"), batch=17, ordered=1)
            exact(result, wanted["result"])
        if name == "streamweights":
            result, = run("mix_coefficients", (2, 1, 1), ["coefficients"], norms=(inputs["positive"] * 20480).astype("<f4"),
                          coefficients=inputs["logits"].astype("<f4"), parameters=inputs["parameters"].astype("<f4"), batch=2)
            close(result, wanted["weights"])
        if name == "expandstreams":
            hidden = numpy.tile(inputs["features"], (1, 1, 640)).astype("<f4")
            for symbol in ("expand_streams", "expand_and_collapse_streams", "collapse_draft"):
                fields = ["hidden"] if symbol == "expand_streams" else ["hidden", "output"]
                expanded, *combined = run(symbol, (20, 3, 1), fields, coefficients=inputs["coefficients"].astype("<f4"),
                                          hidden=hidden, update=numpy.tile(inputs["update"], (1, 640)).astype("<f4"),
                                          output=numpy.zeros((3, 5120), "<f4"), batch=3)
                exact(expanded, hidden if symbol == "collapse_draft" else numpy.tile(wanted["expanded"], (1, 1, 640)))
                if combined:
                    exact(combined[0], numpy.tile(rounded(wanted["result"]), (1, 640)))
        if name == "injectmemory":
            hidden = numpy.zeros((3, 4, 5120), "<f4")
            weights = numpy.zeros((4, 5120), "<f4")
            projection = numpy.zeros((3, 5, 5120), "<f4")
            hidden[:, :, :8] = inputs["hidden"]
            weights[:, :8] = inputs["weights"] / numpy.sqrt(640.0)
            projection[:, :, :8] = inputs["projection"]
            result, = run("inject_engram", (4, 3, 1), ["hidden"], 12288, hidden=hidden, projection=projection,
                          weights=weights, batch=3)
            exact(result[:, :, :8], rounded(wanted["hidden"]))
            exact(result[:, :, 8:], 0)
        if name == "capturestreams":
            result, = run("capture_streams", (20, 3, 1), ["result"], hidden=numpy.tile(inputs["hidden"], (1, 1, 640)).astype("<f4"),
                          result=numpy.zeros((3, 3, 5120), "<f4"), batch=3, layer=2)
            exact(result[:, 2], quantized(numpy.tile(wanted["result"][:, 2], (1, 640))))
            exact(result[:, :2], 0)
        if name == "addresspairs":
            spans = numpy.column_stack((inputs["tables"], inputs["lengths"], numpy.arange(4) * 3,
                                        numpy.full(4, 3), inputs["pages"], numpy.full(4, 8))).astype("<u8")
            pairs, records = run("attention_positions", (1, 1, 1), ["pairs", "records"], spans=spans,
                                 requests=numpy.array([4], "<u8"), batch=12, pairs=numpy.zeros(12, "<i8"),
                                 records=numpy.zeros((12, 2), "<i8"))
            exact(pairs, wanted["pairs"])
            exact(records, wanted["records"])
        if name == "prepareanchors":
            metadata = numpy.column_stack((inputs["tables"], inputs["lengths"], inputs["indices"])).astype("<u8")
            state, vectors, positions, tokens = run("prepare_draft_inputs", (20, 3, 5), ["hidden", "inputs", "positions", "tokens"],
                anchors=numpy.tile(inputs["anchors"], (1, 640)).astype("<f4"), noise=numpy.tile(inputs["noise"], 640).astype("<f4"),
                metadata=metadata, tokens=numpy.empty(3, "<u4"), hidden=numpy.zeros((5, 3, 4, 5120), "<f4"),
                inputs=numpy.zeros((4, 5120), "<f4"), positions=numpy.zeros((5, 3, 2), "<i8"), requests=3)
            exact(state, numpy.tile(wanted["hidden"], (1, 1, 1, 640)))
            exact(vectors, numpy.tile(wanted["inputs"], (1, 640)))
            exact(positions, wanted["positions"])
            exact(tokens, wanted["tokens"])
        if name == "markovbias":
            embedding = numpy.pad(inputs["embedding"], ((0, 0), (0, 252))).astype("<f4")
            head = numpy.pad(inputs["head"], ((0, 0), (0, 252))).astype("<f4")
            logits = numpy.zeros((4, 129280), "<f4")
            logits[:, :8] = inputs["logits"]
            for tile, grid in ((1, (2, 4, 1)), (8, (1, 1, 1))):
                result, = run(f"markov_bias_{tile}", grid, ["logits"], embedding=embedding, head=head, logits=logits,
                              previous=inputs["indices"].astype("<u4"), requests=4)
                exact(result[:, :8], wanted["logits"])
                exact(result[:, 8:], 0)
        if name == "draftconfidence":
            weights = numpy.zeros(5376, "<f4")
            weights[:8], weights[5120:5124] = inputs["weights"][:8], inputs["weights"][8:]
            result, = run("draft_confidence", (5, 3, 1), ["result"], weight=weights,
                          embedding=numpy.pad(inputs["embedding"], ((0, 0), (0, 252))).astype("<f4"),
                          hidden=numpy.pad(inputs["hidden"], ((0, 0), (0, 0), (0, 5112))).astype("<f4"),
                          previous=inputs["indices"].astype("<u4"), result=numpy.zeros((3, 5, 2), "<u4"), requests=3)
            exact(result[:, :, 0], wanted["tokens"])
            close(result[:, :, 1].view("<f4"), wanted["scores"])
        if name == "collapse":
            hidden = numpy.zeros((7, 4, 5120), "<f4")
            hidden[:, :, :13] = inputs["hidden"]
            coefficients = numpy.zeros((7, 24), "<f4")
            coefficients[:, :4] = inputs["coefficients"]
            result, = run("collapse_streams", (20, 5, 1), ["output"], hidden=hidden, coefficients=coefficients,
                          embedding=numpy.zeros((7, 5120), "<f4"), indices=inputs["selected"].astype("<i4"),
                          output=numpy.empty((5, 5120), "<f4"), batch=7, first=0, select_rows=1)
            exact(result[:, :13], wanted["result"])
            exact(result[:, 13:], 0)
        if name == "combine":
            partial = numpy.zeros((42, 5120), "<f4")
            partial[:, :5] = inputs["partial"].reshape(42, 5)
            shared = numpy.zeros((7, 5120), "<f4")
            shared[:, :5] = inputs["shared"]
            result, = run("reduce_experts", (20, 7, 1), ["result"], partial=partial, indices=numpy.arange(42, dtype="<i4"),
                          result=shared, assignments=42, batch=7, shared=1)
            exact(result[:, :5], wanted["result"])
            exact(result[:, 5:], 0)
        if name == "selectexperts":
            for symbol, experts, active in (("route_draft", 128, 3), ("route_experts", 384, 6)):
                copies = active // 3
                logits = numpy.tile(inputs["logits"], (1, experts // 128)).astype("<f4")
                bias = numpy.full(experts, -1000, "<f4")
                bias[:128 * copies] = numpy.tile(inputs["bias"], copies)
                result, = run(symbol, (3, 1, 1), ["result"], (2 * experts + active) * 4,
                              bias=bias, logits=logits, result=numpy.empty((3, active, 2), "<f4"),
                              batch=3, scale=float(inputs["scalar"]))
                for group in range(copies):
                    exact(result[:, group * 3:group * 3 + 3, 0], wanted["routing"] + 128 * group)
                    close(result[:, group * 3:group * 3 + 3, 1], wanted["weights"] / copies)
        if name == "blockprojection":
            vectors = numpy.pad(inputs["features"], ((0, 0), (0, 5088))).astype("<f4")
            weights = numpy.pad(inputs["coefficients"], ((0, 0), (0, 5088))).astype("<f4")
            records = numpy.zeros((8, 2), "<u8")
            records[:, 1] = numpy.arange(8)
            for tile in (1, 8, 16):
                symbol = f"project_pair_{tile}"
                grid = (64 * 32 // signatures[symbol][0], (8 + tile - 1) // tile, 1)
                backing = numpy.zeros((8, 2, 3, 2, 512), "<f4")
                pairs, = run(symbol, grid, ["backing"], storage=["backing"], backing=backing,
                             pairs=lambda pointers: (pointers["backing"].value + numpy.arange(8, dtype="<u8") * 24576).tobytes(),
                             records=records, inputs=vectors, weights=weights, gates=-weights, batch=8, source=1)
                backing[numpy.arange(8), numpy.arange(8) % 2, 1, 0, :64] = wanted["result"]
                backing[numpy.arange(8), numpy.arange(8) % 2, 1, 1, :64] = -wanted["result"]
                exact(pairs, backing)
        if name == "normalizerows":
            result, = run("normalize_compressed_projection", (4, 1, 1), ["result"], 22528,
                          gain=numpy.tile(inputs["gain"], 64).astype("<f4"), pairs=numpy.zeros(4, "<u8"),
                          records=numpy.zeros((4, 2), "<u8"), result=numpy.tile(inputs["values"], (1, 64)).astype("<f4"),
                          batch=4, ordered=1, source=3)
            exact(result, numpy.tile(rounded(wanted["result"]), (1, 64)))
        if name == "quantizeblocks":
            backing = numpy.zeros((2, 4, 2, 512), "<f4")
            addresses = {"address" if field == 0 else f"address_{field}": address("backing", field * 4 * 2 * 512 * 4)
                         if field < 2 else 0 for field in range(8)}
            gathered, = run("gather_projection", (1, 4, 1), ["backing"], storage=["backing"], backing=backing,
                            source=numpy.tile(inputs["values"], (1, 16)).astype("<f4"), batch=4, partitions=2,
                            rank=1, width=128, **addresses)
            backing[:, :, 1] = numpy.tile(wanted["result"], (1, 16))
            exact(gathered, backing)
        if name == "causalattention":
            for symbol, (threads, _) in signatures.items():
                mode = re.fullmatch(r"attention(\d+)_float(\d+)_(\d+)", symbol)
                if not mode and symbol not in ("draft_attention", "flash_attention"):
                    continue
                width = int(mode[1]) if mode else 128
                half = mode[2] == "16" if mode else symbol == "flash_attention"
                dtype = "<f2" if half else "<f4"
                page = numpy.zeros((128, 2, width), dtype)
                page[:7, 0, :8], page[:7, 1, :8] = inputs["keys"], inputs["values"]
                query = numpy.zeros((5, width), dtype)
                query[:, :8] = inputs["queries"] * numpy.sqrt(width / 128)
                flash = symbol == "flash_attention"
                shared = 20480 if flash else (16 * (width + 2) * 4 if threads == 512 else 0)
                result, = run(symbol, (1, 1 if flash else 5, 1), ["result"], shared, ["page", "table"],
                              page=page, table=page_table, records=records_for(numpy.arange(2, 7)),
                              spans=numpy.array([0, 5], "<i4"), tiles=1, query=query, result=numpy.empty_like(query),
                              batch=5, heads=1, groups=1, layer=0)
                if half:
                    numpy.testing.assert_allclose(result[:, :8], wanted["result"], rtol=0.001, atol=0.001)
                else:
                    close(result[:, :8], wanted["result"])
                exact(result[:, 8:], 0)
        if name == "cachekeys":
            for width in (64, 128, 256):
                def split(values):
                    return numpy.concatenate([numpy.tile(values[..., offset::2], (1, width // 8)) for offset in range(2)], axis=1)
                angles = numpy.tile(inputs["angles"], (1, width // 8))
                rotations = numpy.stack((numpy.sin(angles), numpy.cos(angles)), axis=-1).astype("<f4")
                weight = numpy.tile(split(inputs["gain"]), 2).astype("<f4")
                for mode, dtype in (("float16", "<f2"), ("float32", "<f4")):
                    keys = split(inputs["keys"]).astype(dtype)
                    query, page = run(f"prepare_heads{width}_{mode}", (2, 7, 1), ["query", "page"], storage=["page", "table"],
                                      page=numpy.zeros((128, 2, width), dtype), table=page_table, records=records_for(range(7)),
                                      query=keys, key=keys, value=keys, weight=weight, rotations=rotations, batch=7, bias=0,
                                      coefficients=width * 2, heads=1, groups=1, layer=0, epsilon=1e-20)
                    close(query, split(wanted["result"]).astype(dtype))
                    exact(page[:7, 0], query)
                    exact(page[:7, 1], keys)
                    exact(page[7:], 0)
        if name == "historyattention":
            def table(pointers):
                history = numpy.zeros(641, "<u8")
                history[0] = 7
                history[1:8] = pointers["keys"].value + numpy.arange(7) * 1024
                return history.tobytes()

            keys = numpy.zeros((7, 512), "<f4")
            keys[:, :8] = inputs["keys"]
            queries = numpy.zeros((8, 512), "<f4")
            queries[:, :8] = inputs["queries"] * 8
            normalized = rounded(wanted["weights"]) @ keys / wanted["mass"][:, None]
            for symbol in ("shared_attention", "project_history_1", "project_history_2", "project_history_4",
                           "project_history_8", "project_history_8_paired"):
                group = 8 if symbol == "shared_attention" else int(symbol.split("_")[2])
                shared = (signatures[symbol][0] // 32 * 512 + group * 64) * 4
                result, = run(symbol, (8 // group, 1, 1), ["result"], shared, ["keys"], keys=brain(keys),
                              history=table, query=queries, result=numpy.zeros_like(queries), sink=inputs["sink"].astype("<f4"),
                              positions=numpy.zeros((1, 2), "<u8"), rotations=identity(1), batch=1, heads=8, sources=1)
                exact(result, rounded(normalized) if symbol == "shared_attention" else quantized(normalized))
        if name == "normalizerows":
            values = numpy.tile(inputs["values"], (1, 64)).astype("<f4")
            gain = numpy.tile(inputs["gain"], 64).astype("<f4")
            normalized = rounded(numpy.tile(wanted["result"], (1, 64)))
            left, right = normalized[:, 448::2].copy(), normalized[:, 449::2].copy()
            normalized[:, 448::2], normalized[:, 449::2] = left - right * 0.0, right + left * 0.0
            expected = brain(quantized(normalized))
            for symbol in ("cache_shared", "cache_indexed", "cache_replicated_attention_input", "store_replay_source",
                           "store_replicated_replay_source", "store_draft_keys"):
                ranks = 8 if "replicated" in symbol else 1
                store = symbol.startswith("store_")
                draft = symbol == "store_draft_keys"
                width = 256 if draft else 128
                pointers_by_rank = numpy.zeros((ranks, 384), "<u8")

                def table(pointers):
                    pointers_by_rank[:, 0] = pointers["page"].value + numpy.arange(ranks) * width * 1024
                    return pointers_by_rank.tobytes()

                def records(pointers):
                    values = numpy.zeros((4, 2), "<u8")
                    values[:, 0] = pointers["page" if draft else "table"].value
                    values[:, 1] = numpy.arange(4)
                    return values.tobytes()

                grid = (4, 1, 1) if draft else ((5 if store else 6) * ranks, 4, 1)
                page, *history = run(symbol, grid, ["page"] if store else ["page", "history"], 20480,
                                      ["page", "table"], page=numpy.zeros((ranks, width, 512), "<u2"), table=table,
                                      records=records, keys=values, gain=gain, rotations=identity(4), ordered=1, layer=0,
                                      batch=4, ratio=2, source=0, write_compressed=0, compressed=numpy.zeros_like(values),
                                      selected=numpy.zeros((4, 512), "<i4"), history=numpy.zeros((ranks, 4, 641), "<u8"))
                exact(page[:, :4], numpy.tile(expected, (ranks, 1, 1)))
                exact(page[:, 4:], 0)
                if history:
                    expected_rows = numpy.zeros_like(history[0])
                    for index in range(4):
                        expected_rows[:, index, 0] = index + 1
                        expected_rows[:, index, 1:index+2] = pointers_by_rank[:, :1] + numpy.arange(index + 1, dtype="<u8") * 1024
                    exact(history[0], expected_rows)
        if name == "quantizeblocks":
            source = numpy.tile(inputs["values"], (1, 16)).astype("<f4")
            records = numpy.array([[8192, 3]], "<u8")
            expected_history = numpy.zeros((5, 641), "<u8")
            expected_history[:, :4] = [8, 8192, 9216, 10240]

            def keys(pointers):
                expected_history[:, 4:9] = pointers["packed"].value + numpy.arange(5) * 1024
                return ctypes.c_uint64(pointers["packed"].value)

            packed, history = run("index_draft_history", (5, 1, 1), ["packed", "history"], storage=["packed"],
                                  history=numpy.zeros((5, 641), "<u8"), packed=numpy.zeros((5, 512), "<u2"),
                                  records=records, rotations=identity(8), source=source, batch=4, keys=keys, layer=0, requests=1)
            exact(history, expected_history)
            exact(packed, brain(numpy.tile(wanted["result"][[0, 1, 2, 3, 3]], (1, 16))))
        if name == "projectpacked":
            stride = 5120 * 2304 * 17 // 32
            weights = numpy.zeros(3 * stride, "u1")
            for index, width in enumerate((5120, 2304, 5120)):
                offset = index * stride
                codes = weights[offset:offset+32*width//2].reshape(32, -1)
                codes[:, :16] = inputs["packed"] ^ (136 if index == 2 else 0)
                scales = offset + 5120 * 2304 // 2
                weights[scales:scales+width:width//32] = inputs["exponentsmatrix"]

            def records(pointers):
                result = numpy.zeros((4, 3), "<u8")
                result[0, 0] = 3
                result[1:, 0] = pointers["matrices"].value
                result[1:, 1] = numpy.arange(3)
                return result.tobytes()

            expected = rounded(wanted["result"])
            for width in (1, 2):
                vector = numpy.pad(inputs["features"], ((0, 0), (0, 5088)))
                gate, up = run(f"routed_gate_up_{width}", (8 // width, 3, 1), ["gate", "up"],
                               storage=["matrices"], matrices=weights, records=records, assignments=3,
                               vector=brain(vector), gate=numpy.zeros((3, 2304), "<f4"), up=numpy.zeros((3, 2304), "<f4"))
                exact(gate[:, :32], expected)
                exact(up[:, :32], -expected)
                exact(gate[:, 32:], 0)
                exact(up[:, 32:], 0)
                result, = run(f"routed_down_{width}", (4 // width, 3, 1), ["result"], storage=["matrices"],
                              matrices=weights, records=records, assignments=3, vector=vector[:, :2304].astype("<f4"),
                              result=numpy.zeros((3, 5120), "<f4"))
                exact(result[:, :32], expected)
                exact(result[:, 32:], 0)
        if name == "combine":
            vectors = numpy.zeros((7, 7, 5120), "<f4")
            vectors[:, 0, :5] = inputs["shared"]
            vectors[:, 1:, :5] = inputs["partial"]

            def table(pointers, balanced):
                addresses = pointers["vectors"].value + numpy.arange(49, dtype="<u8").reshape(7, 7) * 20480
                if balanced:
                    addresses[:, 1:] += inputs["experts"].astype("<u8")
                    return addresses.tobytes()
                endpoints = numpy.zeros((7, 8, 2), "<u8")
                endpoints[:, :7, 1] = addresses
                return endpoints.tobytes()

            for width in (1, 4):
                for group in ("experts", "balanced"):
                    result, = run(f"combine_{group}_{width}", (20 // width, 7, 1), ["result"], storage=["vectors"],
                                  vectors=vectors, outputs=lambda pointers: table(pointers, True),
                                  endpoints=lambda pointers: table(pointers, False), batch=7, rank=0, partitions=8,
                                  result=numpy.zeros((7, 5120), "<f4"))
                    exact(result[:, :5], wanted["result"])
                    exact(result[:, 5:], 0)
        if name == "quantizeblocks":
            def endpoints(pointers):
                table = numpy.zeros((4, 2, 2), "<u8")
                table[:, 0, 0] = pointers["local"].value + numpy.arange(4) * 10240
                table[:, 0, 1] = pointers["shared"].value + numpy.arange(4) * 20480
                table[:, 1, 0] = pointers["peer"].value + numpy.arange(4) * 10240
                return table.tobytes()

            targets = ["local", "shared", "peer"]
            local, shared, peer = run("distribute_experts", (160, 4, 1), targets, storage=targets, endpoints=endpoints,
                                      local=numpy.zeros((4, 5120), "<u2"), shared=numpy.zeros((4, 5120), "<f4"),
                                      peer=numpy.zeros((4, 5120), "<u2"), batch=4, rank=0, partitions=2,
                                      inputs=numpy.tile(inputs["values"], (1, 160)).astype("<f4"))
            exact(shared, numpy.tile(wanted["result"], (1, 160)))
            exact(local, brain(shared))
            exact(peer[:, :2560], local[:, :2560])
            exact(peer[:, 2560:], 0)
        if name == "dispatchgroups":
            experts = inputs["routingexperts"]
            routes = numpy.column_stack((experts, inputs["weights"])).astype("<f4")
            stride = 18800640

            def records_match(records, picks, tiled):
                exact(records[0, 0], 42)
                exact(records[1:, 0], wanted["destinations"] + 8192)
                exact(records[1:, 1].astype("<u4"), numpy.arange(42) // picks)
                exact(records[1:, 2].astype("<u4").view("<f4"), wanted["factors"])
                if not tiled:
                    exact(records[1:, 1] >> 32, wanted["extras"])
                    exact(records[1:, 2] >> 32, wanted["partners"])

            records, indices, shared, routed = run("dispatch_draft_groups", (20, 14, 1),
                ["records", "indices", "shared", "routed"], inputs=numpy.tile(inputs["features"], (1, 160)).astype("<f4"),
                routes=routes, records=numpy.zeros((43, 3), "<u8"), indices=numpy.zeros((14, 6), "<i4"),
                shared=numpy.zeros((14, 5120), "<f4"), routed=numpy.zeros((14, 5120), "<u2"), batch=14, experts=8192)
            records_match(records, 3, False)
            exact(indices[:, :3], numpy.arange(42).reshape(14, 3))
            exact(indices[:, 3:], -1)
            exact(shared, numpy.tile(wanted["activation"], (1, 160)))
            exact(routed, brain(shared))

            def addresses(pointers):
                table = numpy.zeros(46, "<u8")
                table[0] = 8192
                table[40:43] = [pointers[key].value for key in ("metadata", "indices", "endpoints")]
                table[43:] = (4096, 65536, 1048576)
                return table.tobytes()

            placement = (8192 + numpy.arange(384, dtype="<u8") * stride).repeat(8)
            for balanced in (False, True):
                for tile in (0, 16, 32, 64):
                    symbol = "dispatch_balanced" if balanced else "dispatch_experts"
                    if tile:
                        symbol += f"_tiled_{tile}"
                    targets = ["metadata", "indices", "endpoints", "statistics"]
                    if balanced:
                        targets += ["histogram", "outputs"]
                    metadata, indices, endpoints, statistics, *selection = run(symbol, (1, 2, 1), targets,
                        20064 if tile else 4608, targets[:3], metadata=numpy.zeros(16384, "u1"),
                        indices=numpy.zeros(42, "<i4"), endpoints=numpy.zeros((7, 2), "<u8"),
                        addresses=addresses, statistics=numpy.zeros(2, "<i4"), routes=routes, placement=placement,
                        histogram=numpy.zeros(384, "<i4"), outputs=numpy.zeros((7, 7), "<u8"), batch=7,
                        collect=1, experts=384, layer=0, partitions=1, shared_rows=7, stride=stride)
                    records = metadata[:1032].view("<u8").reshape(43, 3)
                    records_match(records, 6, tile)
                    exact(statistics, [42, 7])
                    exact(endpoints[:, 0], 4096 + numpy.arange(7) * 10240)
                    exact(endpoints[:, 1], 65536 + numpy.arange(7) * 20480)
                    if balanced:
                        histogram, destinations = selection
                        exact(histogram, numpy.bincount(experts, minlength=384))
                        exact(destinations[:, 0], endpoints[:, 1])
                        exact(destinations[:, 1:].ravel(), 1048576 + numpy.arange(42) * 20480)
                    else:
                        exact(indices, numpy.arange(42))
                    if tile:
                        count = int(records[0, 1])
                        tiles = metadata[1032:1032+count*(tile+1)*4].view("<i4").reshape(count, tile+1)
                        offsets = (numpy.bincount(experts) + tile - 1) // tile
                        exact(count, offsets.sum())
                        tile_ids = (offsets.cumsum() - offsets)[experts] + wanted["ordinals"] // tile
                        exact(tiles[:, 0], numpy.bincount(tile_ids, minlength=count))
                        exact(tiles[tile_ids, 1 + wanted["ordinals"] % tile], numpy.arange(1, 43))
        if name == "encodeindices":
            levels = inputs["levels"].astype("<f4").ravel()
            weights = numpy.arange(32, dtype="<f4") - 16
            for heads in (4, 16):
                queries, scaled = run(f"encode_index_queries_{heads}", (32 // heads, 1, 1), ["queries", "weights"],
                                      queries=numpy.tile(levels, (32, 1)), weights=weights, rotations=identity(1),
                                      records=numpy.zeros(2, "<u8"), batch=1)
                exact(queries, numpy.tile(wanted["decoded"].ravel(), (32, 1)))
                exact(scaled, weights / 64)

            def table(pointers):
                addresses = numpy.zeros(384, "<u8")
                addresses[352] = pointers["packed"].value
                return addresses.tobytes()

            packed, = run("store_index_keys", (1, 1, 1), ["packed"], 20480, ["packed", "table"],
                          packed=numpy.empty(68, "u1"), table=table, records=records_for([0], 2),
                          keys=numpy.ones(128, "<f4"), gain=levels, rotations=identity(1), batch=1, source=3, ordered=1)
            exact(packed, wanted["packed"])
        if name == "scorehistory":
            def table(pointers):
                addresses = numpy.zeros(384, "<u8")
                addresses[256] = pointers["packed"].value
                return addresses.tobytes()

            packed = numpy.zeros((520, 68), "u1")
            rows = batch(inputs["features"], 520)
            codes = (numpy.abs(rows) * 2).astype("u1") | ((rows < 0).astype("u1") << 3)
            packed[:, :4] = codes[:, 0::2] | (codes[:, 1::2] << 4)
            packed[:, 64:] = 127
            queries = numpy.zeros((3, 32, 128), "<f4")
            queries[:, :4, :8] = inputs["queries"]
            weights = numpy.zeros((3, 32), "<f4")
            weights[:, :4] = inputs["weights"]
            scores, = run("score_index_history", (9, 3, 1), ["scores"], 16512, ["packed", "table"],
                          table=table, packed=packed, records=records_for([519] * 3, 2), queries=queries,
                          weights=weights, scores=numpy.zeros((3, 520), "<f4"), candidates=numpy.zeros((3, 2048), "<i4"),
                          ratio=1, source=0, peaks=0, groups=65, first_group=0, stripes=9, batch=3, score_stride=520)
            exact(scores, rounded(wanted["scores"][:, numpy.arange(520) % 7]))
        if name == "rankcandidates":
            scores = numpy.full((4, 520), -10, "<f4")
            scores[:, :508] = 10
            scores[:, 508:516] = inputs["scores"]
            records = numpy.zeros((4, 2), "<u8")
            records[:, 1] = 519
            selected, = run("select_index_rows", (4, 1, 1), ["selected"], 8192, scores=scores, records=records,
                            candidates=numpy.zeros((4, 2048), "<i4"), selected=numpy.full((4, 512), -1, "<i4"),
                            batch=4, peaks=0, ratio=1, score_stride=520, source=0)
            exact(selected[:, :508], numpy.tile(numpy.arange(508), (4, 1)))
            exact(selected[:, 508:], 508 + numpy.sort(wanted["order"][:, :4], axis=1))
        if name == "linear":
            for key in ("linear", "rectify"):
                result, = deep("forward." + key, 1, 128, *inputs.values(), numpy.zeros(13))
                exact(result, wanted["rectified" if key == "rectify" else "result"])
            left = numpy.zeros((64, 32), "<f2")
            right = numpy.zeros((32, 64), "<f2")
            bias = numpy.zeros(64, "<f2")
            left[:, :9] = inputs["values"]
            right[:9, :13] = inputs["weights"].T
            bias[:13] = inputs["bias"]
            for symbol, field in (("plain", "result"), ("relu", "rectified"), ("gelu", "gaussian"),
                                  ("silu", "swish"), ("swish", "swish")):
                result, = deep("activated." + symbol, 1, 128, left, right, numpy.ones((64, 64), "<f2"), bias)
                reference = numpy.tile(wanted[field].astype("<f2"), (64, 1))
                if symbol in ("plain", "relu"):
                    exact(result[:, :13], reference)
                else:
                    numpy.testing.assert_allclose(result[:, :13], reference, atol=1e-6, rtol=0.001)
                exact(result[:, 13:], 0)
        if name == "linearpair":
            result, = deep("forward.linearpair", 1, 128, *inputs.values(), numpy.zeros(9))
            exact(result, wanted["result"])
            result, activation = deep("forward.saved", 1, 128, *inputs.values(), numpy.zeros(9), numpy.zeros(7), results=2)
            exact(result, wanted["result"])
            exact(activation, numpy.maximum(0, inputs["first"] @ inputs["values"] + inputs["bias"]))
        if name == "activate":
            result, = deep("forward.relu", 2, 128, batch(inputs["values"], 131), numpy.zeros(131))
            exact(result, batch(wanted["values"], 131))
        if name == "resetcounts":
            for group in ("draft", "decoder"):
                arrays = deep(group + ".initialize", 4, 128, numpy.ones(512, "<f4"), numpy.ones(512, "<f4"), results=2)
                for array in arrays:
                    exact(array, batch(wanted["counts"].ravel(), 512))
        if name in ("capturelayer", "remember"):
            untouched = numpy.frombuffer(bytes([63 if "data" in plan["slots"][-1] else 0]) * 8, "<f8")[0]
        if name == "capturelayer":
            features, = deep("draft.capture", 64, 256, batch(inputs["hidden"].T, 4096).T.astype("<f4").copy(),
                             int(inputs["layer"]), 4, numpy.full((4, 5, 4096), untouched, "<f4"))
            exact(features, numpy.tile(wanted["features"].astype("<f4"), (1, 1, 512)))
        if name == "masktokens":
            tokens, = deep("draft.mask", 1, 512, int(inputs["token"]), numpy.zeros(512, "<i8"))
            exact(tokens[:8], wanted["tokens"])
            exact(tokens[8:], wanted["tokens"][-1])
        if name == "forkcache":
            copied, states = deep("decoder.fork", 16, 128, numpy.tile(inputs["cache"], (2, 32)).astype("<f4"),
                                  int(inputs["keep"]), numpy.tile(inputs["states"], (1, 64)).astype("<f4"),
                                  numpy.zeros((8, 256), "<f4"), numpy.zeros((4, 512), "<f4"), results=2)
            exact(copied[:4], numpy.tile(wanted["copied"], (1, 32)))
            exact(copied[4:], 0)
            exact(states, numpy.tile(wanted["representations"], (1, 64)))
        if name == "remember":
            states, = deep("decoder.remember", 16, 128, numpy.tile(inputs["hidden"], (1, 64)).astype("<f4"),
                           int(inputs["position"]), 4, numpy.full((8, 512), untouched, "<f4"))
            exact(states, numpy.tile(wanted["states"].astype("<f4"), (1, 64)))
        if name == "loadprompt":
            sequence, = deep("decoder.prefix", 1, 512, inputs["prompt"], int(inputs["keep"]), numpy.ones(512, "<i8"))
            exact(sequence, numpy.pad(wanted["sequence"], (0, 504)))
        if name == "emptyrequests":
            sequence, progress, pages = deep("decoder.empty", 4, 512, numpy.ones((4, 512), "<i8"),
                                             numpy.zeros((4, 5), "<i8"), numpy.full((4, 4), 255, "u1"), results=3)
            exact(sequence, numpy.tile(wanted["sequence"], (1, 64)))
            exact(progress, wanted["progress"])
            exact(pages, numpy.tile(wanted["pages"], (1, 2)))
        if name == "schedule":
            state = numpy.zeros((4, 5), "<i8")
            state[:, 0] = inputs["progress"]
            state[:, 1] = inputs["limits"]
            progress, positions = deep("decoder.schedule", 1, 1, 3, state, numpy.zeros((32, 2), "<i8"), results=2)
            exact(positions[:12], wanted["positions"])
            exact(progress[:, 0], wanted["progress"])
            exact((positions[:, 1] >= 0).sum(), wanted["count"])
        if name == "accept":
            for offset in (0, 1):
                sequence, accepted = deep("decoder.accept", 1, 1, inputs["predictions"][offset:], 0,
                                          inputs["sequence"][offset:], numpy.zeros(4, "<i8"), results=2)
                exact(sequence, wanted["sequence"][offset:])
                exact(accepted, wanted["accepted"][offset:offset+4])
        if name == "repeatsequence":
            sequence = inputs["indices"]
            for offset in (0, 3, 6):
                sequence, = deep("decoder.repeat", 1, 1, 2 + offset, 4 + offset, numpy.pad(sequence[:12], (0, 2)))
            exact(sequence[:12], wanted["indices"])
        if name == "transition":
            rules = numpy.zeros((3, 25), "<i8")
            rules[:, 0] = 8
            rules[:, 1::3] = numpy.arange(8)
            rules[:, 2::3] = 25 * inputs["edges"]
            rules[:, 3::3] = inputs["distances"]
            state = numpy.zeros((4, 5), "<i8")
            state[:, 4] = 25 * inputs["states"]
            progress, = deep("decoder.transition", 4, 1, rules, rules.size, numpy.zeros(3, "<i8"), 3,
                             inputs["indices"], state)
            exact(progress[:, 4], 25 * wanted["nextstate"])
            for lane, node in enumerate(state[:, 4]):
                for key, extra in (("constrain", ()), ("verify_constrain", (inputs["indices"], 0))):
                    scores, = deep("decoder." + key, 4, 256, rules, rules.size, int(node), 4, *extra, numpy.ones(1024, "<f4"))
                    exact(numpy.isfinite(scores[:8]), wanted["permitted"][lane])
                    exact(scores[8:], -numpy.inf)
        if name == "greedy":
            scores = numpy.full((4, 1024), -1000, "<f4")
            scores[:, :8] = inputs["scores"]
            sequence, selected = deep("decoder.greedy", 1, 256, scores[0], 2, numpy.zeros(8, "<i8"),
                                      numpy.zeros(1, "<i8"), results=2)
            exact(sequence[2], wanted["winner"][0])
            exact(selected, wanted["winner"][:1])
            selected, = deep("decoder.verify_greedy", 4, 256, scores, numpy.zeros(4, "<i8"))
            exact(selected, wanted["winner"])
        if name == "rankcandidates":
            scores = numpy.full((4, 1024), -1000, "<f4")
            scores[:, :8] = inputs["scores"]
            for key, count in (("rank", 1), ("verify_rank", 4)):
                order, = deep("decoder." + key, count, 256, scores, numpy.zeros((count, 1024), "<u8"))
                exact(~order[:, :8].astype("<u4"), wanted["order"][:count])
            logits = numpy.full((5, 151936), -1000, "<f4")
            logits[1:, :8] = inputs["scores"]
            candidates, = deep("draft.shortlist", 596, 256, logits, numpy.zeros((4, 2384), "<u8"))
            exact(~candidates[:, :8].astype("<u4"), wanted["order"])
            best, = deep("draft.merge", 4, 256, candidates, numpy.zeros((4, 16), "<u8"))
            exact(~best[:, :8].astype("<u4"), wanted["order"])
        if name == "mergecandidates":
            values = inputs["sortedpairs"].reshape(4, 8)
            key = ((values + 8) * 16).astype("<u8") * 256 + (8 - numpy.arange(8, dtype="<u8"))
            source = numpy.zeros((4, 1024), "<u8")
            source[:, :8] = key
            for symbol, count in (("merge", 1), ("verify_merge", 4)):
                order, = deep("decoder." + symbol, 4 * count, 256, source, 4, 8, numpy.zeros_like(source))
                exact(8 - (order[:count, :8] & 255), wanted["result"][:count])
        if name == "nucleus":
            scores = numpy.full((4, 1024), -1000, "<f4")
            scores[:, :8] = inputs["sortedscores"]
            order = numpy.tile(~numpy.arange(1024, dtype="<u4").astype("<u8"), (4, 1))
            for prefix, count in (("", 1), ("verify_", 4)):
                cumulative, = deep("decoder." + prefix + "probabilities", count * 4, 256, scores, order,
                                   6, 0.75, 0.05, numpy.zeros((count, 1024)))
                close(cumulative[:, :8], wanted["cumulative"][:count])
                extra = () if prefix else (3, numpy.zeros(8, "<i8"))
                selections = deep("decoder." + prefix + "sample", count, 1024, order, cumulative, 6, 0.9,
                                  inputs["uniforms"], 4, 0, *extra, numpy.zeros(count, "<i8"), results=1 if prefix else 2)
                exact(selections[-1], wanted["winner"][:count])
                if not prefix:
                    exact(selections[0][3], wanted["winner"][0])
        if name == "penalize":
            for row, history in enumerate(inputs["indices"]):
                scores = numpy.pad(inputs["scores"][row].astype("<f4"), (0, 1016))
                for symbol in ("penalize", "verify_penalize"):
                    result, = deep("decoder." + symbol, 1, 512, 1.25, 7, history, 2, 0.25, 0.125, scores)
                    close(result[:8], wanted["scores"][row])
                    exact(result[8:], 0)
        if name == "choose":
            logits = numpy.full((8, 151936), -1000, "<f4")
            logits[1:5, :8] = inputs["scores"]
            projected = numpy.zeros((8, 256), "<f4")
            projected[1:5, :4] = inputs["selection"]
            tables = numpy.zeros((151936 + 16, 256), "<u2")
            tables[:8, :4] = brain(inputs["tablesbefore"])
            tables[151936:151944, :4] = brain(inputs["tablesafter"])
            keys = numpy.tile(~numpy.arange(16, dtype="<u8"), (7, 1))
            tokens, = deep("draft.choose", 1, 32, tables, logits, projected, keys, 0,
                           numpy.pad(inputs["seedtoken"].reshape(1), (0, 7)))
            exact(tokens[1:5], wanted["tokens"])
        if name == "embedding":
            weights = packed8(numpy.tile(inputs["weights"], (1, 16)), 1 / 16)
            tokens = inputs["embeddingindices"].copy()
            tokens[tokens < 0] = inputs["indices"][-1 - tokens[tokens < 0]]
            output, = deep("decoder.embedding", 32, 128, weights, tokens, 0, 7, numpy.ones((8, 512), "<f4"))
            exact(output[:7], numpy.tile(wanted["result"], (1, 16)))
            exact(output[7], 0)
        if name == "squaregradients":
            values = numpy.tile(inputs["values"], (1, 64)).astype("<f4")
            scale = numpy.tile(inputs["weight"], 64 * 3).astype("<f4")
            for symbol, arguments, rows in (("attention_norm", (0, 4, values), 4),
                                            ("feedforward_norm", (0, 4, values), 4),
                                            ("verify_norm", (values, 0), 4),
                                            ("final_norm", (4, values, values.size), 1)):
                result, = deep("decoder." + symbol, rows, 128, scale, *arguments, numpy.zeros((rows, 512), "<f4"))
                close(result, numpy.tile(wanted["result"][-rows:], (1, 64)))
            for symbol, arguments in (("normalize", (3, 4)), ("final_norm", ())):
                result, = deep("draft." + symbol, 4, 128, brain(numpy.tile(inputs["weight"], 512 * 11)),
                               *arguments, numpy.tile(values, (1, 8)), numpy.zeros((4, 4096), "<f4"))
                close(result, numpy.tile(wanted["result"], (1, 512)))
        if name == "mixrows":
            shifts = numpy.zeros((4, 4096), "<f4")
            coefficients = numpy.zeros((4, 4, 256), "<f4")
            values = numpy.zeros((4, 4096), "<f4")
            columns = numpy.array([0, 1, 2, 3, 16, 17, 18, 19])
            values[:, columns] = inputs["values"]
            coefficients[:, :, :2] = numpy.tile(inputs["scales"], (1, 2, 1))
            shifts[:, columns] = numpy.tile(inputs["shifts"], (2, 1))
            for symbol, field in (("mix", "result"), ("residual", "residual")):
                target = numpy.zeros_like(values)
                if field == "residual":
                    target[:, columns] = inputs[field]
                output, = deep("draft." + symbol, 64, 256, brain(shifts), 0, values, coefficients, target)
                exact(output[:, columns], wanted[field])
        if name == "blockprojection":
            for symbol, depth, columns, arguments in (("coefficients", 4096, 1024, (0,)), ("down", 12288, 4096, (0,)),
                                                       ("fusion", 20480, 4096, (8,)), ("history", 4096, 6144, (0, 8)),
                                                       ("output", 4096, 4096, (0,)), ("project", 4096, 6144, (0,)),
                                                       ("selection", 4096, 256, ())):
                features = numpy.pad(inputs["features"].astype("<f4"), ((0, 0), (0, depth - 32)))
                start = 4096 if symbol == "history" else 0
                weights = numpy.pad(brain(inputs["coefficients"]), ((start, 0), (0, depth - 32)))
                output, = deep("draft." + symbol, 16, 128, weights, *arguments, features, numpy.zeros((8, columns), "<f4"))
                exact(output[:, start:start+64], wanted["result"])
                exact(output[:, :start], 0)
                exact(output[:, start+64:], 0)
            features = numpy.pad(inputs["features"].astype("<f4"), ((0, 0), (0, 480)))
            weights = packed8(numpy.pad(inputs["coefficients"], ((0, 0), (0, 480))), 1)
            for symbol, arguments, rows in (("project", (0, 8), 8), ("scores", (), 1), ("verify_scores", (), 4)):
                output, = deep("decoder." + symbol, 16, 128, weights, *arguments, features, numpy.zeros((rows, 1024), "<f4"))
                exact(output[:, :64], wanted["result"][:rows])
        if name == "projectresidual":
            for symbol, depth in (("attention_residual", 512), ("feedforward_residual", 1024)):
                features = numpy.pad(inputs["hidden"].astype("<f4"), ((0, 0), (0, depth - 5)))
                weights = packed8(numpy.pad(inputs["weights"], ((0, 0), (0, depth - 5))), 1 / 16)
                residual = numpy.pad(inputs["residual"].astype("<f4"), ((0, 0), (0, 504)))
                output, = deep("decoder." + symbol, 2, 128, weights, 0, 4, features, residual, numpy.zeros_like(residual))
                exact(output[:, :8], wanted["residual"])
        if name == "siluargument":
            matrices = [packed8(numpy.pad(values, ((0, 0), (0, 507))), 1 / 16) for values in inputs["weights"]]
            features = numpy.pad(inputs["hidden"].astype("<f4"), ((0, 0), (0, 507)))
            output, = deep("decoder.silu_product", 2, 128, *matrices, 0, 4, features, numpy.zeros((4, 1024), "<f4"))
            close(output[:, :8], wanted["result"])
            weights = numpy.zeros((12288 + 8, 4096), "<u2")
            weights[:8, :5] = brain(inputs["weights"][0])
            weights[12288:, :5] = brain(inputs["weights"][1])
            output, = deep("draft.silu_product", 2, 128, weights, 0, numpy.tile(numpy.pad(features, ((0, 0), (0, 3584))), (2, 1)),
                           numpy.zeros((8, 12288), "<f4"))
            close(output[:, :8], numpy.tile(wanted["result"], (2, 1)))
        if name == "rotaryheads":
            for group, heads, keys in (("decoder", 4, 2), ("draft", 32, 8)):
                values = inputs["values"].astype("<f4")
                gain = numpy.tile(inputs["gain"].astype("<f4"), 2)
                projected = numpy.tile(values[:, None, :], (1, heads + keys * 2, 1))
                projected[:, heads + keys:] *= -1
                query = numpy.zeros((8, heads, 128), "<f4")
                cache = numpy.full((2, 512, keys, 128), -8, "<f4")
                extra = (8,) if group == "decoder" else ()
                scales = gain if group == "decoder" else brain(gain)
                rotated, cached = deep(group + ".rotary", 8 * (heads + keys), 128, scales, projected,
                                       0, 3, *extra, query, cache, results=2)
                close(rotated, numpy.tile(wanted["result"][:, None, :], (1, heads, 1)))
                close(cached[0, 3:11], numpy.tile(wanted["result"][:, None, :], (1, keys, 1)))
                exact(cached[1, 3:11], projected[:, heads + keys:])
                exact(cached[:, :3], -8)
                exact(cached[:, 11:], -8)
                if group == "draft":
                    saved, = deep("draft.cache", 8 * keys, 128, scales, projected, 0, 3, 8, cache)
                    exact(saved, cached)
        if name == "causalattention":
            queries = numpy.zeros((8, 4, 128), "<f4")
            queries[:5, :, :8] = inputs["queries"][:, None, :]
            cache = numpy.zeros((2, 512, 2, 128), "<f4")
            cache[0, :7, :, :8] = inputs["keys"][:, None, :]
            cache[1, :7, :, :8] = inputs["values"][:, None, :]
            output, = deep("decoder.attention", 32, 128, queries, cache, 0, 2, 5, numpy.ones_like(queries))
            close(output[:5, :, :8], numpy.tile(wanted["result"][:, None, :], (1, 4, 1)))
            exact(output[5:], 0)
            exact(output[:, :, 8:], 0)
            for row in range(5):
                length = row + 3
                repeated = (8 + length - 1) // length * length
                memory = numpy.zeros((2, 512, 8, 128), "<f4")
                memory[:, :repeated] = numpy.tile(cache[:, :length], (1, repeated // length, 4, 1))
                query = numpy.tile(queries[row, 0], (32, 1))
                result, = deep("draft.attention", 32, 128, query, memory, 0, 0, repeated - 8, numpy.zeros_like(query))
                close(result[:, :8], numpy.tile(wanted["result"][row], (32, 1)))
                exact(result[:, 8:], 0)
        if name == "partialattention":
            query = numpy.zeros((4, 128), "<f4")
            heads = numpy.arange(4)
            query[heads, heads % 2] = numpy.sqrt(128)
            memory = numpy.zeros((2, 2048, 2, 128), "<f4")
            for part in range(3):
                memory[0, :5, :, :2] = inputs["scores"][:, part].T.reshape(5, 2, 2)
                memory[1, :5, :, :2] = inputs["values"][:, part].T.reshape(5, 2, 2)
                result, = deep("decoder.partition_attention", 16, 128, query, memory, 0, 4,
                               numpy.zeros((4, 4, 130), "<f4"))
                close(result[:, 0, 128:], wanted["result"][:, part, :2])
                close(result[heads, 0, heads % 2], wanted["result"][:, part, 2])
                exact(result[:, 1:], 0)
        if name == "mergeattention":
            records = numpy.zeros((4, 4, 130), "<f4")
            records[:, :3, :128] = inputs["answers"][:, :, None]
            records[:, :3, 128] = inputs["maxima"]
            records[:, :3, 129] = inputs["positive"]
            result, = deep("decoder.merge_attention", 4, 128, records, 1026, numpy.zeros((4, 128), "<f4"))
            close(result, numpy.tile(wanted["result"][:, None], (1, 128)))
    def report(label, declared, actual):
        observations.append(f"{label} {len(actual)}/{len(declared)} symbols exercised: " +
                            " ".join(key + "=" + ",".join(sorted(actual[key])) for key in sorted(actual)))
        missing = set(declared) - actual.keys()
        if missing and full:
            raise ValueError(f"{label} untested {sorted(missing)}")

    for label, suffix in (("DeepX", False), ("Compiler", True)):
        report(label, [key for key in deep_signatures if key.startswith("activated.") == suffix],
               {key: variants for key, variants in deep_compared.items() if key.startswith("activated.") == suffix})
    for handle in deep_programs.values():
        call("cuModuleUnload", handle)
    report("TileLang", signatures, compared)
    call("cuModuleUnload", program)

def reduction_schedules(parameters, rows):
    axes, prefix, body = independent_axes(structure(rows), parameters)
    (row, height), = axes
    start, loop, store = body
    column, width = loop[1]
    load, combine, assign = loop[2]
    accumulator, = start[2]
    source, target = parameters.values()
    require(not prefix and start == ("_copy", (0.0,), (accumulator,)) and loop[0] == "loop"
            and load[:2] == ("ndarray/_at", ("*[0,-1]", row, column))
            and combine[:2] == ("_add", (accumulator, load[2][0]))
            and assign == ("_copy", combine[2], (accumulator,))
            and store == ("ndarray/_set", (row, accumulator), ("*[0,1]",))
            and source["shape"] == [height, width] and target["shape"] == [height],
            "expected a row sum with zero identity")
    threads = 1 << (width - 1).bit_length()
    block = f"""
@T.prim_func(s_tir=True)
def NAME({source['symbol']}: T.Buffer(({height},{width}), 'float64'), {target['symbol']}: T.Buffer(({height},), 'float64')):
    T.func_attr({{"tirx.noalias": True}})
    for group in T.thread_binding({height}, thread="blockIdx.x"):
        for lane in T.thread_binding({threads}, thread="threadIdx.x"):
            shared = T.alloc_buffer(({threads},), "float64", scope="shared")
            shared[lane] = T.if_then_else(lane < {width}, {source['symbol']}[group,lane], T.float64(0.0))
            T.tvm_storage_sync("shared")
"""
    ordered = f"""            if lane == 0:
                total = T.float64(0.0)
                for item in T.serial({width}):
                    total = total + shared[item]
                {target['symbol']}[group] = total
"""
    tree = ""
    stride = threads // 2
    while stride:
        tree += f"""            if lane < {stride}:
                shared[lane] = shared[lane] + shared[lane + {stride}]
            T.tvm_storage_sync("shared")
"""
        stride //= 2
    tree += f"""            if lane == 0:
                {target['symbol']}[group] = shared[0]
"""
    for name, schedule in (("ordered", ordered), ("tree", tree)):
        yield dict(name=name, source=block.replace("NAME", name) + schedule, slots=[source, target],
                   blocks=height, threads=threads, parallel=height)


def check_order(options):
    with layout(SOURCE.read_text()) as (handle, space, connection):
        slots, rows, arrays = read_function(handle, "sumrows")
        parameters = parameters_for(slots, options.dynamic)
        height, width = parameters["*[0,-1]"]["shape"]
        parameters["*[0,-1]"]["test"] = ([1e16, 1.0, -1e16, 1.0] + [0.0] * (width - 4)) * height
        expected = reference(space, connection, "sumrows", parameters, options.seed)
        plans = [lower("sumrows", rows, parameters, arrays), *reduction_schedules(parameters, rows)]
    artifacts = evaluate(options, plans)
    results = {name: base64.b64decode(output["result"]) for name, output in artifacts["outputs"].items()}
    require(expected["result"] == results["sumrows"] == results["ordered"] == struct.pack("<d", 1.0) * height,
            "ordered reduction differs from KVLang")
    require(results["tree"] == struct.pack("<d", 2.0) * height, "expected a rounding counterexample")
    print("KVLang 1.0, ordered CUDA 1.0, shared ordered CUDA 1.0, shared tree CUDA 2.0")
    return plans, artifacts

def evaluate(options, plans):
    controls = ""
    if options.native:
        tests = PROJECT / "runtimec3/rwkernellaunch/tests/cuda.cu"
        controls = tests.read_text().split("#else", 1)[0] + "\n#endif\n"
        controls += "\n".join(path.read_text() for path in sorted((PROJECT / "tutorial/cuda").glob("_*.cu")))
    program = "\n".join(map(inspect.getsource, (check_inference, check_external, check_triton, check_tilelang, device_run)))
    program += "\nprint(json.dumps(device_run(*parameters)))"
    command = ["env", f"PYTHONPATH={options.packages}",
               f"LD_LIBRARY_PATH={options.packages}/nvidia/cu13/lib:/usr/local/cuda/lib64",
               "PATH=/usr/local/cuda/bin:/usr/bin:/bin", "TVM_FFI_DISABLE_TORCH_C_DLPACK=1",
               "TVM_BACKTRACE=1", "python3", "-c",
               "import json, sys; program, parameters = json.load(sys.stdin); exec(program)"]
    if options.host:
        command = ["ssh", "-T", "-o", "BatchMode=yes", options.host, shlex.join(command)]
    parameters = [plans, controls, options.external, options.seed, options.triton, options.tilelang, not options.functions]
    response = subprocess.run(command, input=json.dumps([program, parameters]), text=True, stdout=subprocess.PIPE)
    require(response.returncode == 0, "TVM or CUDA execution failed")
    return json.loads(response.stdout)


def verify(plan, expected, outputs):
    count = 0
    deviations = 0
    maximum = 0.0
    for slot in plan["slots"]:
        if not slot["output"]:
            continue
        name = slot["name"]
        reference = expected[name]
        result = base64.b64decode(outputs[name])
        require(len(reference) == len(result), name)
        count += len(reference) // slot["width"]
        if reference == result:
            continue
        require(slot["element"] == "float64" and plan["approximate"],
                f"{plan['name']} bit mismatch in {name}")
        for offset in range(0, len(reference), 8):
            left, right = reference[offset:offset+8], result[offset:offset+8]
            if left == right:
                continue
            wanted, = struct.unpack("<d", left)
            actual, = struct.unpack("<d", right)
            require(math.isclose(wanted, actual, rel_tol=1e-12, abs_tol=1e-13),
                    f"{plan['name']} {name}[{offset // 8}] {wanted} != {actual}")
            deviations += 1
            maximum = max(maximum, abs(wanted - actual))
    return count, deviations, maximum


def check_effects(space, connection, slots, options):
    require(slots[1][2] & (CONDITIONAL_WRITE | READ_WRITE) == CONDITIONAL_WRITE, "expected w")
    for trial, (fresh, writes) in enumerate(((False, 0), (True, 0), (False, 3), (True, 3)), 1):
        parameters = parameters_for(slots, options.dynamic)
        parameters["*[0,-1]"]["test"] = [0.0] * writes + [0.5] * (131 - writes)
        absent = ("values",) if fresh and writes == 0 else ()
        result = reference(space, connection, "dropout", parameters, options.seed + trial, fresh, absent)
        if not absent:
            untouched = bytes([0 if fresh else 0x3f]) * (8 * (131 - writes))
            require(result["values"] == bytes(8 * writes) + untouched, "partial write changed other elements")
    print("dropout w: zero writes keep absent output absent, first write zero-fills a new array, bound elements survive")


def sweep(options):
    source = SOURCE.read_text()
    names = options.functions or re.findall(r"^def (\w+)\(", source, re.MULTILINE)
    plans, expected = [], {}
    with layout(source) as (handle, space, connection):
        for name in names:
            slots, rows, arrays = read_function(handle, name)
            parameters = parameters_for(slots, options.dynamic)
            plan = lower(name, rows, parameters, arrays)
            if name == "spin":
                parameters["*[0,-1]"]["data"] = base64.b64encode(struct.pack("<q", 4096)).decode()
                parameters["*[0,3]"]["data"] = base64.b64encode(struct.pack("<q", -1)).decode()
            else:
                expected[name] = reference(space, connection, name, parameters, options.seed, options.fresh)
            plans.append(plan)
            if name == "dropout":
                check_effects(space, connection, slots, options)
    print("KVLang", len(plans), "functions", flush=True)
    artifacts = evaluate(options, plans)
    print(artifacts["device"], artifacts["architecture"], "TVM", artifacts["version"])
    if artifacts["compared"]:
        print("Native CUDA comparisons", len(artifacts["compared"]), *artifacts["compared"])
    for message in artifacts["observations"]:
        print(message)
    totals = [0, 0, 0.0]
    for plan in plans:
        name = plan["name"]
        if name == "spin":
            outputs = artifacts["outputs"][name]
            iterations, elapsed, sink = (struct.unpack("<q", base64.b64decode(outputs[key]))[0]
                                         for key in ("iterations", "elapsed", "sink"))
            require(elapsed >= 4096 and iterations > 0 and sink == (iterations if iterations == 4096 else -1),
                    "clock loop violated its stopping rule")
            print("spin device-only", iterations, "iterations", elapsed, "cycles")
            continue
        count, differences, error = verify(plan, expected[name], artifacts["outputs"][name])
        print(name, plan["parallel"], count, differences, error)
        totals = [totals[0] + count, totals[1] + differences, max(totals[2], error)]
    print("verified", len(expected), "CPU comparisons", len(plans) - len(expected), "device-only", *totals)
    return plans, artifacts


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("functions", nargs="*")
    parser.add_argument("--host")
    parser.add_argument("--packages", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--seed", type=int, default=708)
    parser.add_argument("--external")
    parser.add_argument("--triton")
    parser.add_argument("--tilelang")
    parser.add_argument("--native", action="store_true")
    parser.add_argument("--fresh", action="store_true")
    parser.add_argument("--dynamic", type=int, default=131)
    parser.add_argument("--ordering", action="store_true")
    options = parser.parse_args()
    require(options.dynamic > 0, "positive dynamic length required")
    require(not options.ordering or not (options.functions or options.native or options.external or options.triton or options.tilelang or options.fresh),
            "use --ordering separately")
    plans, artifacts = check_order(options) if options.ordering else sweep(options)
    stem = "ordering" if options.ordering else "kernels"
    options.output.mkdir(parents=True, exist_ok=True)
    (options.output / f"{stem}.tir").write_text("\n".join(plan["source"] for plan in plans))
    (options.output / f"{stem}.cu").write_text(artifacts["source"])
    (options.output / f"{stem}.cubin").write_bytes(base64.b64decode(artifacts["binary"]))


if __name__ == "__main__":
    main()
