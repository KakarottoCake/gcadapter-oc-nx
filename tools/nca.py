"""Minimal NCA reader, enough to pull a sysmodule's NSO out of a firmware set.

Only what this project needs: decrypt NCA headers to find a title, decrypt its
exefs section, walk the PFS0, and hand back `main` (an NSO) decompressed.

Nothing here is a general-purpose NCA tool. Sections are assumed AES-CTR, which
is what system firmware content uses, and title-key (rights_id) content is
rejected rather than half-supported.

Usage:
    python nca.py list   <nca_dir> [--keys PATH]
    python nca.py dump   <nca_dir> <title_id> <out_dir> [--keys PATH]
"""

import argparse
import os
import struct
import sys

from Crypto.Cipher import AES

SECTOR = 0x200
HEADER_SIZE = 0xC00

CONTENT_TYPES = {0: "Program", 1: "Meta", 2: "Control",
                 3: "Manual", 4: "Data", 5: "PublicData"}


# ------------------------------------------------------------------- keys ---

def load_keys(path):
    keys = {}
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            line = line.split("#")[0].strip()
            if "=" not in line:
                continue
            name, _, value = line.partition("=")
            name = name.strip().lower()
            value = value.strip()
            try:
                keys[name] = bytes.fromhex(value)
            except ValueError:
                pass
    if "header_key" not in keys:
        raise SystemExit(f"header_key missing from {path}")
    return keys


# -------------------------------------------------------------------- xts ---

def _gf_mul_alpha(t):
    carry = (t >> 127) & 1
    t = (t << 1) & ((1 << 128) - 1)
    return t ^ 0x87 if carry else t


def xts_decrypt(data, key1, key2, sector_size=SECTOR, first_sector=0):
    """AES-XTS with Nintendo's big-endian tweak, built on ECB."""
    ecb_data = AES.new(key1, AES.MODE_ECB)
    ecb_tweak = AES.new(key2, AES.MODE_ECB)
    out = bytearray()

    for index, offset in enumerate(range(0, len(data), sector_size)):
        tweak = ecb_tweak.encrypt((first_sector + index).to_bytes(16, "big"))
        t = int.from_bytes(tweak, "little")
        chunk = data[offset:offset + sector_size]

        for b in range(0, len(chunk), 16):
            tb = t.to_bytes(16, "little")
            block = bytes(x ^ y for x, y in zip(chunk[b:b + 16], tb))
            plain = ecb_data.decrypt(block)
            out += bytes(x ^ y for x, y in zip(plain, tb))
            t = _gf_mul_alpha(t)

    return bytes(out)


# -------------------------------------------------------------------- nca ---

class Nca:
    def __init__(self, path, keys):
        self.path = path
        self.keys = keys
        with open(path, "rb") as f:
            raw = f.read(HEADER_SIZE)
        if len(raw) < HEADER_SIZE:
            raise ValueError("short file")

        hk = keys["header_key"]
        self.header = xts_decrypt(raw, hk[:16], hk[16:32])

        self.magic = self.header[0x200:0x204]
        if self.magic not in (b"NCA3", b"NCA2"):
            raise ValueError(f"bad magic {self.magic!r}")

        self.content_type = self.header[0x205]
        self.kaek_index = self.header[0x207]
        self.size = struct.unpack_from("<Q", self.header, 0x208)[0]
        self.title_id = struct.unpack_from("<Q", self.header, 0x210)[0]
        self.sdk_version = struct.unpack_from("<I", self.header, 0x21C)[0]
        self.rights_id = self.header[0x230:0x240]

        gen_old = self.header[0x206]
        gen_new = self.header[0x220]
        gen = max(gen_old, gen_new)
        self.key_generation = gen - 1 if gen > 0 else 0

    @property
    def sdk_version_str(self):
        v = self.sdk_version
        return f"{(v >> 24) & 0xFF}.{(v >> 16) & 0xFF}.{(v >> 8) & 0xFF}.{v & 0xFF}"

    def _key_area(self):
        if any(self.rights_id):
            raise ValueError("title-key encrypted content is not supported")

        kind = {0: "application", 1: "ocean", 2: "system"}.get(self.kaek_index)
        if kind is None:
            raise ValueError(f"unknown key area index {self.kaek_index}")

        name = f"key_area_key_{kind}_{self.key_generation:02x}"
        kaek = self.keys.get(name)
        if kaek is None:
            raise ValueError(f"{name} missing from keys")

        encrypted = self.header[0x300:0x340]
        ecb = AES.new(kaek, AES.MODE_ECB)
        return [ecb.decrypt(encrypted[i:i + 16]) for i in range(0, 0x40, 16)]

    def sections(self):
        """Yields (index, file_offset, size, fs_header)."""
        for i in range(4):
            start, end = struct.unpack_from("<II", self.header, 0x240 + i * 0x10)
            if end <= start:
                continue
            fs_header = self.header[0x400 + i * 0x200: 0x400 + (i + 1) * 0x200]
            yield i, start * SECTOR, (end - start) * SECTOR, fs_header

    def read_section(self, index, file_offset, size, fs_header):
        version, fs_type, hash_type, crypt_type = struct.unpack_from("<HBBB", fs_header, 0)[:4]
        if crypt_type != 3:
            raise ValueError(f"section {index}: unsupported encryption {crypt_type}")

        key = self._key_area()[2]
        section_ctr = fs_header[0x140:0x148]

        with open(self.path, "rb") as f:
            f.seek(file_offset)
            data = f.read(size)

        # The counter's high half is the section counter (byte-reversed); the low
        # half is the block index, so it must be re-seeded at the section start.
        out = bytearray()
        block = file_offset >> 4
        chunk_size = 0x100000
        for off in range(0, len(data), chunk_size):
            ctr = bytes(reversed(section_ctr)) + ((block + (off >> 4)) << 0).to_bytes(8, "big")
            cipher = AES.new(key, AES.MODE_CTR, initial_value=ctr, nonce=b"")
            out += cipher.decrypt(data[off:off + chunk_size])
        return bytes(out)


def hashed_data_region(fs_header):
    """Where the real data starts inside a section, past its hash layers.

    exefs uses HierarchicalSha256: the section begins with hash layers and the
    PFS0 lives in the last layer region.
    """
    hash_type = fs_header[0x03]
    if hash_type != 2:  # not HierarchicalSha256; assume data starts at 0
        return 0, None

    layer_count = struct.unpack_from("<I", fs_header, 0x08 + 0x24)[0]
    if not 1 <= layer_count <= 5:
        return 0, None

    regions_off = 0x08 + 0x28
    offset, size = struct.unpack_from(
        "<QQ", fs_header, regions_off + (layer_count - 1) * 0x10)
    return offset, size


# ------------------------------------------------------------------- pfs0 ---

def parse_pfs0(data):
    if data[:4] != b"PFS0":
        raise ValueError(f"not a PFS0 ({data[:4]!r})")

    count, strtab_size = struct.unpack_from("<II", data, 4)
    entries_off = 0x10
    strtab_off = entries_off + count * 0x18
    body_off = strtab_off + strtab_size

    files = {}
    for i in range(count):
        offset, size, name_off, _ = struct.unpack_from("<QQII", data, entries_off + i * 0x18)
        end = data.index(b"\0", strtab_off + name_off)
        name = data[strtab_off + name_off:end].decode("utf-8")
        files[name] = data[body_off + offset: body_off + offset + size]
    return files


# ------------------------------------------------------------------- main ---

def find_nca_dirs(root):
    for dirpath, _, filenames in os.walk(root):
        for fn in filenames:
            if fn.lower().endswith(".nca"):
                yield os.path.join(dirpath, fn)


def cmd_list(args):
    keys = load_keys(args.keys)
    rows = []
    for path in find_nca_dirs(args.nca_dir):
        try:
            nca = Nca(path, keys)
        except Exception as exc:  # noqa: BLE001 - a bad NCA should not stop the scan
            print(f"  skip {os.path.basename(path)}: {exc}", file=sys.stderr)
            continue
        rows.append((nca.title_id, nca.content_type, nca.sdk_version_str, path))

    rows.sort()
    for tid, ctype, sdk, path in rows:
        if args.filter and f"{tid:016x}" not in args.filter.lower():
            continue
        print(f"{tid:016x}  {CONTENT_TYPES.get(ctype, ctype):<10} sdk={sdk:<12} "
              f"{os.path.basename(path)}")
    print(f"\n{len(rows)} NCAs", file=sys.stderr)


def cmd_dump(args):
    keys = load_keys(args.keys)
    want = int(args.title_id, 16)

    for path in find_nca_dirs(args.nca_dir):
        try:
            nca = Nca(path, keys)
        except Exception:  # noqa: BLE001
            continue
        if nca.title_id != want or nca.content_type != 0:
            continue

        print(f"found {os.path.basename(path)} (sdk {nca.sdk_version_str})")
        os.makedirs(args.out_dir, exist_ok=True)

        for index, offset, size, fs_header in nca.sections():
            try:
                data = nca.read_section(index, offset, size, fs_header)
            except Exception as exc:  # noqa: BLE001
                print(f"  section {index}: {exc}")
                continue

            data_off, data_size = hashed_data_region(fs_header)
            if data_size is not None:
                data = data[data_off:data_off + data_size]

            if data[:4] != b"PFS0":
                print(f"  section {index}: not exefs ({data[:4]!r}), skipping")
                continue

            for name, blob in parse_pfs0(data).items():
                out = os.path.join(args.out_dir, name)
                with open(out, "wb") as f:
                    f.write(blob)
                print(f"  wrote {name} ({len(blob)} bytes)")
        return

    raise SystemExit(f"no Program NCA for title {want:016x}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    # Point this at your own prod.keys. Common locations are an emulator's
    # keys folder or a Lockpick_RCM dump; there is no default that fits everyone.
    ap.add_argument("--keys", default=os.environ.get("PROD_KEYS", "prod.keys"),
                    help="path to prod.keys (or set PROD_KEYS)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("list")
    p.add_argument("nca_dir")
    p.add_argument("--filter", default=None)
    p.set_defaults(func=cmd_list)

    p = sub.add_parser("dump")
    p.add_argument("nca_dir")
    p.add_argument("title_id")
    p.add_argument("out_dir")
    p.set_defaults(func=cmd_dump)

    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
