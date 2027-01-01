# SPDX-License-Identifier: BSD-3-Clause
"""Build a raw LZ4 HC block using the host liblz4 shared library."""

import ctypes
from pathlib import Path
import sys


def encode(image, library):
    lib = ctypes.CDLL(library)
    lib.LZ4_compress_HC.argtypes = [
        ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int
    ]
    out = ctypes.create_string_buffer(lib.LZ4_compressBound(len(image)))
    size = lib.LZ4_compress_HC(image, out, len(image), len(out), 12)
    if size <= 0:
        raise ValueError("LZ4 HC compression failed")
    return out.raw[:size]


def decode(block, size, library):
    lib = ctypes.CDLL(library)
    lib.LZ4_decompress_safe.argtypes = [
        ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int
    ]
    out = ctypes.create_string_buffer(size)
    if lib.LZ4_decompress_safe(block, out, len(block), size) != size:
        raise ValueError("invalid LZ4 block")
    return out.raw


if __name__ == "__main__":
    image = Path(sys.argv[1]).read_bytes()
    block = encode(image, sys.argv[3])
    Path(sys.argv[2]).write_text(
        f"#define IMAGE_BYTES {len(image)}U\n"
        "static const unsigned char block[] = {\n"
        + ",\n".join(",".join(map(str, block[i:i+24])) for i in range(0, len(block), 24))
        + "\n};\n"
    )
    print(f"IAP LZ4 HC: {len(image)} -> {len(block)} bytes")
