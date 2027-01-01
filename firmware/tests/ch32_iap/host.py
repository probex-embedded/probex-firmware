# SPDX-License-Identifier: BSD-3-Clause
"""Offline checks of V317 host framing and abort behavior."""

import struct
import unittest
from unittest.mock import Mock
from ch32_iap import (
    BASE,
    META,
    WCHLINKE_APP_END,
    WCHLINKE_META,
    START,
    END,
    manifest,
    frames,
    upgrade,
)


class Host(unittest.TestCase):
    def test_wrap(self):
        image = bytes(109544)
        start, *packets = frames(image)
        self.assertEqual(start, START)
        self.assertEqual(len(packets), 3652)
        for i, p in enumerate(packets):
            index = i % 1826
            self.assertEqual(
                p[:4],
                struct.pack(
                    "<BBH",
                    0x80 if i < 1826 else 0x82,
                    44 if index == 1825 else 60,
                    index * 60 & 65535,
                ),
            )

    def test_abort(self):
        for error in (b"\1\0", b"\0", TimeoutError()):
            dev = Mock()
            dev.write.side_effect = lambda ep, b, timeout: len(b)
            dev.read.side_effect = [bytes(2), error]
            with self.assertRaises(IOError):
                upgrade(dev, b"x")
            self.assertEqual(dev.write.call_count, 2)
            self.assertNotEqual(dev.write.call_args.args[1], END)

    def test_manifest(self):
        limit = META
        image = bytearray(0x1E0)
        struct.pack_into("<I", image, 0, 0x2000006F)
        struct.pack_into("<I", image, 64, BASE)
        image.extend(f"PX:ch32v317:19:{limit}:1.0.0\0".encode())
        struct.pack_into("<2I", image, 4, len(image), ~len(image) & 0xFFFFFFFF)
        manifest(image, limit, "1.0.0")
        bad_inv = bytearray(image)
        struct.pack_into("<I", bad_inv, 8, 0)
        for bad in (
            b"",
            bytes(8192) + image,
            bytes(image[:-1]),
            bytes(bad_inv),
            image.replace(b"317", b"307"),
            image + bytes(limit - BASE),
        ):
            with self.assertRaises(ValueError):
                manifest(bad, limit, "1.0.0")
        with self.assertRaises(ValueError):
            manifest(image, limit, "2.0.0")

    def test_wchlinke_manifest(self):
        limit = WCHLINKE_META
        max_size = WCHLINKE_APP_END - BASE
        self.assertEqual(max_size, 122880)
        image = bytearray(0x1E0)
        struct.pack_into("<I", image, 0, 0x2000006F)
        struct.pack_into("<I", image, 56, BASE)
        struct.pack_into("<2I", image, 0x50, 0x12345678, 0x39373533)
        image.extend(f"PX:wchlinke:20:{limit}:1.0.0\0".encode())
        info = manifest(image, limit, "1.0.0", board="wchlinke")
        self.assertEqual(info["board"], "wchlinke")
        self.assertEqual(info["profile"], 20)
        self.assertEqual(info["limit"], WCHLINKE_META)
        self.assertEqual(info["meta"], WCHLINKE_META)
        exact_max = bytes(image).ljust(max_size, b"\xff")
        exact_info = manifest(exact_max, limit, "1.0.0", board="wchlinke")
        self.assertEqual(exact_info["length"], 122880)
        no_magic = bytearray(image)
        struct.pack_into("<I", no_magic, 0x50, 0)
        for bad in (
            b"",
            bytes(8192) + image,
            bytes(no_magic),
            image.replace(b"wchlinke", b"ch32v317"),
            exact_max + b"\xff",
            image + bytes(limit - BASE),
        ):
            with self.assertRaises(ValueError):
                manifest(bad, limit, "1.0.0", board="wchlinke")
        with self.assertRaises(ValueError):
            manifest(image, META, "1.0.0", board="wchlinke")


if __name__ == "__main__":
    unittest.main()
