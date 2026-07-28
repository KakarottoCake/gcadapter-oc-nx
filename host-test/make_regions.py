"""Apply the 1000Hz patch to a usb.bin copy and dump the before/after 32 bytes,
so the region can be disassembled and eyeballed. Args: <usb.bin> <offset_hex> <outdir>."""
import sys, os

img, off_hex, outdir = sys.argv[1], sys.argv[2], sys.argv[3]
off = int(off_hex, 16)
patch = bytes.fromhex("6c1a40396b0080529f0d00716c818c1a2b0080528b1d1033cb0200b91f2003d5")

data = bytearray(open(img, "rb").read())
os.makedirs(outdir, exist_ok=True)
open(os.path.join(outdir, "orig_region.bin"), "wb").write(bytes(data[off:off + 32]))
data[off:off + 32] = patch
open(os.path.join(outdir, "patched_region.bin"), "wb").write(bytes(data[off:off + 32]))
print(f"wrote regions from {img} at {off_hex}")
