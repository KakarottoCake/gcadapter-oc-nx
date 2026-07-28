"""Byte-pattern search over a flat sysmodule image.

Used to locate device tables and constants that a disassembly search misses,
e.g. a VID/PID pair stored as data rather than materialised as an immediate.

Usage:
    python scan.py <image.bin> <hex_pattern> [more_patterns...]
    python scan.py hid.bin 7e053703 3703

Patterns are hex byte strings; `??` matches any byte.
"""

import argparse
import re
import sys


def compile_pattern(text):
    text = text.replace(" ", "").lower()
    if len(text) % 2:
        raise SystemExit(f"odd-length pattern: {text}")

    out = []
    for i in range(0, len(text), 2):
        byte = text[i:i + 2]
        if byte == "??":
            out.append(b".")
        else:
            out.append(re.escape(bytes([int(byte, 16)])))
    return re.compile(b"".join(out), re.DOTALL)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("image")
    ap.add_argument("patterns", nargs="+")
    ap.add_argument("--limit", type=int, default=32)
    ap.add_argument("--context", type=int, default=0,
                    help="bytes of surrounding data to print per hit")
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        data = f.read()

    print(f"{args.image}: {len(data)} bytes")
    for text in args.patterns:
        rx = compile_pattern(text)
        hits = [m.start() for m in rx.finditer(data)]
        print(f"\n{text}: {len(hits)} hit(s)")
        for off in hits[:args.limit]:
            if args.context:
                lo = max(0, off - args.context)
                hi = min(len(data), off + len(text) // 2 + args.context)
                print(f"  0x{off:08x}  {data[lo:hi].hex(' ')}")
            else:
                print(f"  0x{off:08x}")
        if len(hits) > args.limit:
            print(f"  ... {len(hits) - args.limit} more")


if __name__ == "__main__":
    main()
