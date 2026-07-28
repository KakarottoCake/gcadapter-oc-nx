"""List the files inside a PFS0/NSP partition. Usage: python pfs0ls.py <file.nsp>"""
import struct, sys

data = open(sys.argv[1], "rb").read()
print("magic:", data[:4])
if data[:4] != b"PFS0":
    sys.exit("not a PFS0")

count, strtab = struct.unpack_from("<II", data, 4)
eo = 0x10
so = eo + count * 0x18
for i in range(count):
    off, size, noff, _ = struct.unpack_from("<QQII", data, eo + i * 0x18)
    end = data.index(b"\0", so + noff)
    print(f"  {data[so + noff:end].decode()}: {size} bytes")
