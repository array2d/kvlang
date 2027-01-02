import ctypes
import os
from pathlib import Path
import sys

project = Path(__file__).resolve().parents[2]
extension = "dylib" if sys.platform == "darwin" else "so"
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
space.kvspaceResolveOffset.argtypes = (*path_arguments, ctypes.POINTER(length))

text_strict = 4
header_size = 16


def check(status, key):
    if status:
        raise OSError(-status, os.strerror(-status), key)


def address_of(handle, key, size, anchor, encoding):
    offset = length()
    check(space.kvspaceResolveOffset(handle, key, size, anchor, encoding, ctypes.byref(offset)), key)
    return space.kvspaceXvalueInProcessAddress(handle) + offset.value


def read(store, *paths):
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
