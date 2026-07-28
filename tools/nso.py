"""NSO0 reader: decompress a sysmodule into a flat image at its memory layout.

The output image is laid out at the segments' memory offsets so that addresses
in a disassembly line up with runtime addresses (relative to the module base),
which is what a patch pattern has to be expressed against.

Usage:
    python nso.py info <main>
    python nso.py flat <main> <out.bin>
"""

import argparse
import struct
import sys

import lz4.block

SEG_NAMES = ("text", "rodata", "data")


class Nso:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.raw = f.read()

        if self.raw[:4] != b"NSO0":
            raise SystemExit(f"{path}: not an NSO (magic {self.raw[:4]!r})")

        self.flags = struct.unpack_from("<I", self.raw, 0x0C)[0]

        self.segments = []
        for i, header_off in enumerate((0x10, 0x20, 0x30)):
            file_off, mem_off, size = struct.unpack_from("<III", self.raw, header_off)
            comp_size = struct.unpack_from("<I", self.raw, 0x60 + i * 4)[0]
            self.segments.append({
                "name": SEG_NAMES[i],
                "file_off": file_off,
                "mem_off": mem_off,
                "size": size,
                "comp_size": comp_size,
                "compressed": bool(self.flags & (1 << i)),
            })

        self.bss_size = struct.unpack_from("<I", self.raw, 0x3C)[0]

    def segment_data(self, seg):
        blob = self.raw[seg["file_off"]: seg["file_off"] + seg["comp_size"]]
        if not seg["compressed"]:
            return blob[:seg["size"]]
        return lz4.block.decompress(blob, uncompressed_size=seg["size"])

    def flat(self):
        end = max(s["mem_off"] + s["size"] for s in self.segments) + self.bss_size
        image = bytearray(end)
        for seg in self.segments:
            data = self.segment_data(seg)
            image[seg["mem_off"]: seg["mem_off"] + len(data)] = data
        return bytes(image)


def cmd_info(args):
    nso = Nso(args.path)
    print(f"flags=0x{nso.flags:x} bss=0x{nso.bss_size:x}")
    for seg in nso.segments:
        print(f"  {seg['name']:<7} mem=0x{seg['mem_off']:08x} size=0x{seg['size']:07x} "
              f"file=0x{seg['file_off']:07x} comp=0x{seg['comp_size']:07x} "
              f"{'lz4' if seg['compressed'] else 'raw'}")


def cmd_flat(args):
    nso = Nso(args.path)
    image = nso.flat()
    with open(args.out, "wb") as f:
        f.write(image)
    print(f"wrote {args.out} ({len(image)} bytes)")
    for seg in nso.segments:
        print(f"  {seg['name']:<7} at 0x{seg['mem_off']:08x}..0x{seg['mem_off']+seg['size']:08x}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("info")
    p.add_argument("path")
    p.set_defaults(func=cmd_info)

    p = sub.add_parser("flat")
    p.add_argument("path")
    p.add_argument("out")
    p.set_defaults(func=cmd_flat)

    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
