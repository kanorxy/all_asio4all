# tools\only_manifest.py - EXACTLY one RT_MANIFEST left in a PE: ours.
#
#   python only_manifest.py <exe> <manifest.xml>
#
# The MinGW CRT links its own default manifest (id 1) into the exe; Windows
# may read that one first, and it has no comctl32 v6 dependency, so standard
# controls render with the v5 look. This tool removes every existing
# RT_MANIFEST record (every language variant of every common id) via the
# official UpdateResourceW API, then adds ours.
import ctypes
import ctypes.wintypes as wt
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.BeginUpdateResourceW.restype = wt.HANDLE
k32.BeginUpdateResourceW.argtypes = [wt.LPCWSTR, wt.BOOL]
k32.UpdateResourceW.restype = wt.BOOL
k32.UpdateResourceW.argtypes = [wt.HANDLE, wt.LPCWSTR, wt.LPCWSTR,
                                wt.DWORD, ctypes.c_void_p, wt.DWORD]
k32.EndUpdateResourceW.restype = wt.BOOL
k32.EndUpdateResourceW.argtypes = [wt.HANDLE, wt.BOOL]

RT_MANIFEST = ctypes.c_wchar_p(24)   # MAKEINTRESOURCEW(24)

# Language ids worth trying for deletion. Wrong languages are no-ops.
DELANGS = [0, 0x0400, 0x0409, 0x0407, 0x040A, 0x040C, 0x0410, 0x0412,
           0x0415, 0x0419, 0x0809, 0x0C0A, 0x0C09, 0x1009, 0x04E4]
DEIDS = ["1", "2", "3"]


def main(pe_path, manifest_path):
    with open(manifest_path, "rb") as f:
        data = f.read()

    up = k32.BeginUpdateResourceW(pe_path, False)
    if not up:
        print("BeginUpdateResource failed", ctypes.get_last_error())
        return 1

    removed = 0
    for ident in DEIDS:
        for lang in DELANGS:
            if k32.UpdateResourceW(up, RT_MANIFEST, ident, lang, None, 0):
                removed += 1

    if not k32.UpdateResourceW(up, RT_MANIFEST, "1", 0,
                               ctypes.c_char_p(data), len(data)):
        print("UpdateResource(add) failed", ctypes.get_last_error())
        k32.EndUpdateResourceW(up, False)
        return 2
    if not k32.EndUpdateResourceW(up, False):
        print("EndUpdateResource failed", ctypes.get_last_error())
        return 3
    print(f"ok: removed {removed} record(s), added ours "
          f"({len(data)} bytes) to {pe_path}")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("usage: only_manifest.py <pe> <manifest>")
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2]))