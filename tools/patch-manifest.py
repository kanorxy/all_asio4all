# tools\patch-manifest.py - replaces every RT_MANIFEST payload inside a
# built PE with our own manifest (comctl32 v6 dependency + dpiAware).
#
# Why: the MinGW linker refuses to merge two non-default manifests
# ("multiple non-default manifests") and keeps the CRT default, which has
# no comctl32 v6 dependency - so controls render unthemed. There is no mt.exe
# on this machine, so we patch the finished binary directly.
#
# What it does, deterministically:
#   1. Walk the real resource directory tree (type -> name/id -> language),
#      using absolute RVAs from the data entries.
#   2. For every resource whose payload looks like an XML manifest, replace
#      the payload bytes in place, NUL-padding so the size is unchanged and
#      the tree needs no relocation.
#   3. If no manifest resource is found, fall back to scanning every
#      "<assembly" occurrence in the .rsrc section and overwriting the
#      longest run up to the next NUL.
#
# Usage: python patch-manifest.py <exe-or-dll> <manifest-file>
import struct
import sys


def main(pe_path, manifest_path):
    with open(pe_path, "rb") as f:
        data = bytearray(f.read())
    with open(manifest_path, "rb") as f:
        new_manifest = f.read()

    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[e_lfanew:e_lfanew + 4] == b"PE\x00\x00", "not a PE"
    nsec = struct.unpack_from("<H", data, e_lfanew + 6)[0]
    opt_size = struct.unpack_from("<H", data, e_lfanew + 20)[0]
    opt = e_lfanew + 24
    assert struct.unpack_from("<H", data, opt)[0] == 0x20B, "expected PE32+"
    rsrc_rva, rsrc_size = struct.unpack_from("<II", data, opt + 112 + 2 * 8)
    if rsrc_rva == 0:
        # No resource section at all (a plain DLL): nothing to patch.
        print(f"no .rsrc section in {pe_path}; nothing to patch")
        return 0

    secs = opt + opt_size
    sections = []
    for i in range(nsec):
        base = secs + i * 40
        vsize, vaddr, rsize, raddr = struct.unpack_from("<IIII", data, base + 8)
        sections.append((vaddr, max(vsize, rsize), raddr))

    def rva_to_off(rva):
        for vaddr, span, raddr in sections:
            if vaddr <= rva < vaddr + span:
                return raddr + (rva - vaddr)
        raise ValueError(f"bad rva {rva:#x}")

    rsrc_off = rva_to_off(rsrc_rva)
    patched = 0

    def patch_payload(payload_off, size):
        nonlocal patched
        if size == 0:
            return True
        if len(new_manifest) > size:
            print(f"FATAL: new manifest ({len(new_manifest)}) larger "
                  f"than resource ({size})")
            return False
        data[payload_off:payload_off + size] = new_manifest.ljust(size, b"\x00")
        patched += 1
        print(f"patched manifest at file off {payload_off:#x} (size {size})")
        return True

    def looks_like_manifest(off):
        return bytes(data[off:off + 40]).lstrip(b"\x00").startswith(b"<assembly")

    # ---- 1. proper resource-directory walk ------------------------------
    def walk_dir(off, depth):
        nonlocal patched
        if depth > 6 or off is None:
            return True
        nnamed = struct.unpack_from("<H", data, off + 12)[0]
        nids = struct.unpack_from("<H", data, off + 14)[0]
        if nnamed + nids == 0 or nnamed + nids > 5000:
            return True
        for i in range(nnamed + nids):
            entry = off + 16 + i * 8
            name_or_id, off_to_data = struct.unpack_from("<II", data, entry)
            if name_or_id & 0x80000000:
                # Leaf: the data entry sits at entry+8:
                # {OffsetToData(ABSOLUTE rva), Size, CodePage, Reserved}.
                otd, size = struct.unpack_from("<II", data, entry + 8)
                if size == 0 or otd & 0x80000000:
                    continue
                try:
                    payload = rva_to_off(otd)
                except ValueError:
                    continue
                if not looks_like_manifest(payload):
                    continue
                if not patch_payload(payload, size):
                    return False
            else:
                try:
                    child = rva_to_off(off_to_data)
                except ValueError:
                    continue
                if not walk_dir(child, depth + 1):
                    return False
        return True

    walk_dir(rsrc_off, 0)

    # ---- 2. fallback: scan raw .rsrc for XML manifests ------------------
    if patched == 0:
        pos = rsrc_off
        found = 0
        while True:
            idx = data.find(b"<assembly", pos, rsrc_off + rsrc_size)
            if idx < 0:
                break
            # Back up over an XML declaration if present.
            start = idx
            decl = data.rfind(b"<?xml", rsrc_off, idx)
            if decl >= 0 and idx - decl < 120:
                start = decl
            # Find the terminating NUL.
            end = data.find(b"\x00", idx, rsrc_off + rsrc_size)
            if end < 0:
                end = rsrc_off + rsrc_size
            size = end - start
            if size >= len(new_manifest):
                print(f"fallback: patching raw manifest at {start:#x} "
                      f"(size {size})")
                data[start:end] = new_manifest.ljust(size, b"\x00")
                patched += 1
                found += 1
                pos = end
            else:
                pos = idx + 1
        if found:
            print("note: used the raw-scan fallback; verify visually")

    if patched == 0:
        print("FATAL: no manifest resource found")
        return 1

    with open(pe_path, "wb") as f:
        f.write(data)
    print(f"patched {patched} manifest resource(s) in {pe_path}")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("usage: patch-manifest.py <pe> <manifest>")
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2]))