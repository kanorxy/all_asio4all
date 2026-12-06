# tools\patch_manifest.py - leaves exactly ONE RT_MANIFEST in a PE: ours.
#
#   python patch_manifest.py <exe> <manifest.xml>
#
# Strategy (official Win32 API via ctypes):
#   1. BeginUpdateResourceW
#   2. remove every existing RT_MANIFEST record (id "1", every language)
#   3. add our manifest as id "1", language 0x04E4 (neutral)
#   4. EndUpdateResourceW
# The loader reads the first RT_MANIFEST it finds; with only one record
# left, that is ours, and the CRT default (no comctl32 v6 dependency) is
# gone.
import ctypes
import ctypes.wintypes as wt
import sys

RT_MANIFEST = ctypes.c_wchar_p(24)  # MAKEINTRESOURCEW(24)
LANG_NEUTRAL = 0  # MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL) == 0


def main(pe_path, manifest_path):
    with open(manifest_path, "rb") as f:
        data = f.read()

    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.BeginUpdateResourceW.restype = wt.HANDLE
    k32.BeginUpdateResourceW.argtypes = [wt.LPCWSTR, wt.BOOL]
    k32.UpdateResourceW.restype = wt.BOOL
    k32.UpdateResourceW.argtypes = [wt.HANDLE, wt.LPCWSTR, wt.LPCWSTR,
                                    wt.WORD, ctypes.c_void_p, wt.UINT]
    k32.EndUpdateResourceW.restype = wt.BOOL
    k32.EndUpdateResourceW.argtypes = [wt.HANDLE, wt.BOOL]
    up = k32.BeginUpdateResourceW(pe_path, False)
    if not up:
        print("BeginUpdateResource failed", ctypes.get_last_error())
        return 1

    # Remove every language variant of the id-1 manifest. UpdateResourceW
    # with NULL data deletes the record.
    for lang in range(0x10000):
        if lang & 0x8000:
            continue
        k32.UpdateResourceW(up, RT_MANIFEST, "1", lang, None, 0)
    # Also the neutral and user-default variants, plus a few common ids
    # some toolchains use.
    for ident in ("1", "2", "3"):
        for lang in (0, LANG_NEUTRAL, 0x0409, 0x04E4):
            k32.UpdateResourceW(up, RT_MANIFEST, ident, lang, None, 0)

    ok = k32.UpdateResourceW(up, RT_MANIFEST, "1", LANG_NEUTRAL,
                             ctypes.c_char_p(data), len(data))
    if not ok:
        print("UpdateResource(add) failed", ctypes.get_last_error())
        k32.EndUpdateResourceW(up, False)
        return 2
    if not k32.EndUpdateResourceW(up, False):
        print("EndUpdateResource failed", ctypes.get_last_error())
        return 3
    print(f"manifest replaced in {pe_path} ({len(data)} bytes)")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("usage: patch_manifest.py <pe> <manifest>")
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2]))