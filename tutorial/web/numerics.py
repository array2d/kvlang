import ctypes
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
from textwrap import dedent

from playwright.sync_api import expect

project = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(project))
from tutorial.support.kvspace import address_of, header_size, space, text_strict


cases = [
    ("change", (-9, 129, 3), (0, 0)),
    ("change", (0, 129, 99), (99, 12771)),
    ("change", (1, 129, 2), (3, 387)),
    ("change", (200, 129, 0), (99, 12771)),
    ("fclamp", (-5.0, 0.0, 4.0), (0.0,)),
    ("fclamp", (3.0, 0.0, 4.0), (3.0,)),
    ("fclamp", (7.5, 2.0, 6.75), (6.75,)),
    ("squareddistance", (0.125, 2.0, 8.0, 7.0), (87.015625,)),
    ("squareddistance", (1.0, 1.0, -1.0, 3.0), (8.0,)),
    ("squareddistance", (9.0, 21.0, 9.0, 21.0), (0.0,)),
    ("target", (-1,), (0.0, 5.0)),
    ("target", (0,), (0.0, 5.0)),
    ("target", (1,), (5.0, -16.0)),
    ("target", (2,), (-1.0, -41.0)),
    ("target", (90,), (0.0, 5.0)),
]


def definition(path, name):
    source = (project / path).read_text()
    return dedent(re.search(r"(?ms)^([ \t]*)def " + name + r"\(.*?^\1}", source)[0])


def program():
    controls = "tutorial/3d/islands/controls.kv"
    lines = ["""def change(*int64 #step, *int64 #unitprice) -> (*int64 #quantity, *int64 #total) {
    amount:int64 = *quantity + *step
    if (amount < 0) { amount = 0 }
    if (amount > 99) { amount = 99 }
    *quantity = amount
    *total = amount × *unitprice
}""", definition("stdlib/math.kv", "2"), definition("stdlib/English/English.kv", "fclamp"), definition(controls, "squareddistance"),
             definition(controls, "target"), "def test() -> () {"]
    outputs = {}
    for name, inputs, expected in cases:
        arguments = list(inputs)
        targets = []
        for value in expected:
            leaf = "value" + str(len(outputs))
            kind = "int64" if isinstance(value, int) else "float64"
            outputs[leaf] = dict(function=name, inputs=inputs, expected=value, langtype=kind)
            if name == "change" and not targets:
                lines.append(f"    {leaf}:{kind} = {arguments.pop()}")
                targets.append(leaf)
            else:
                targets.append(leaf + ":" + kind)
        target = targets[0] if len(targets) == 1 else "(" + ", ".join(targets) + ")"
        call = f"{name}({', '.join(map(str, arguments))})"
        lines.append(f"    {call} -> {target}" if name == "change" else f"    {target} = {call}")
    return "\n".join([*lines, "}"]), outputs


def native(source, outputs):
    with tempfile.TemporaryDirectory() as directory:
        store = f"shm://{directory}/library"
        binaries = project / "bin"
        subprocess.run([binaries / "rwkernellayout", store, "clang", *sorted((project / "rwkernel").rglob("_*.c"))],
                       check=True, stdout=subprocess.DEVNULL)
        subprocess.run([binaries / "kvlanglayout", "/dev/stdin", store], check=True, input=source, text=True,
                       stdout=subprocess.DEVNULL)
        subprocess.run([binaries / "kvlang", "run", store, "/lib/test"], check=True)
        connection = space.kvspaceConnect(store.encode())
        assert connection
        try:
            for leaf, output in outputs.items():
                path = f"/vthread/@uint64:1/@uint32:1/{leaf}".encode()
                address = address_of(connection, path, len(path), None, text_strict)
                size, attributes, storage = struct.unpack_from("<QHB", ctypes.string_at(address, header_size))
                assert size == 8 and storage == 0
                output["native"] = ctypes.string_at(address, header_size + size + attributes).hex()
        finally:
            space.kvspaceClose(connection)


def compare(page):
    source, outputs = program()
    native(source, outputs)
    page.goto("/tutorial/#/cpu/01-basics/arith.kv")
    expect(page.locator("#execution")).to_have_text("done")
    page.locator("#editor").fill(source)
    page.locator("#run").click()
    expect(page.locator("#vid")).to_have_value("2")
    expect(page.locator("#execution")).to_have_text("done")
    for leaf, output in outputs.items():
        key = page.locator(f'#inspector [data-key="/vthread/@uint64:2/@uint32:1/{leaf}"]')
        expect(key.locator(".key-type")).to_have_text(output["langtype"])
        parts = key.locator(".key-bytes dd").all_text_contents()
        output["browser"] = bytes.fromhex(" ".join(parts)).hex()
        assert output["native"] == output["browser"], output
        encoding = "<q" if output["langtype"] == "int64" else "<d"
        assert bytes.fromhex(parts[1]) == struct.pack(encoding, output["expected"]), output
    report = project / "build/webassembly/numerics.json"
    report.write_text(json.dumps(outputs, indent=2) + "\n")
    print(f"Matched {len(cases)} calls and {len(outputs)} complete xvalues between Chrome and native")
