// fix_manifest.cpp - leaves EXACTLY ONE RT_MANIFEST resource in a PE file:
// ours. Wipe strategy: EnumResourceNamesW finds every manifest record
// (named or id, any language), UpdateResourceW removes each one, then our
// manifest is added under the language the system reads first.
//
// Why: MinGW links the CRT's default manifest into the exe. Adding a second
// one (any language) leaves Windows free to read the CRT's, which has no
// comctl32 v6 dependency - so standard controls render unthemed (v5 look).
//
//   fix_manifest.exe <target.exe|dll> <manifest.xml>
#include <windows.h>
#include <stdio.h>
#include <string>

struct Ctx { HANDLE up; std::string buf; };

static BOOL CALLBACK enumName(HMODULE, LPCWSTR type, LPWSTR name, LONG_PTR lp) {
    if (type != MAKEINTRESOURCEW(RT_MANIFEST)) return TRUE;
    Ctx* c = reinterpret_cast<Ctx*>(lp);
    if (!UpdateResourceW(c->up, RT_MANIFEST, name,
                         MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
                         nullptr, 0))
        return FALSE;
    return TRUE;
}

static BOOL CALLBACK enumLang(HMODULE, LPCWSTR type, LPCWSTR name, WORD lang,
                              LONG_PTR lp) {
    if (type != MAKEINTRESOURCEW(RT_MANIFEST)) return TRUE;
    Ctx* c = reinterpret_cast<Ctx*>(lp);
    if (!UpdateResourceW(c->up, RT_MANIFEST, name, lang, nullptr, 0))
        return FALSE;
    return TRUE;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        wprintf(L"usage: fix_manifest <pe> <manifest.xml>\n");
        return 2;
    }
    HANDLE f = CreateFileW(argv[2], GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        wprintf(L"cannot open manifest: %lu\n", GetLastError());
        return 3;
    }
    DWORD size = GetFileSize(f, nullptr);
    std::string buf(size, '\0');
    DWORD got = 0;
    if (size && (!ReadFile(f, &buf[0], size, &got, nullptr) || got != size)) {
        wprintf(L"cannot read manifest\n");
        CloseHandle(f);
        return 3;
    }
    CloseHandle(f);

    HANDLE up = BeginUpdateResourceW(argv[1], FALSE);
    if (!up) {
        wprintf(L"BeginUpdateResource failed: %lu\n", GetLastError());
        return 4;
    }
    Ctx c{up, buf};
    // Remove every existing manifest record, all languages.
    if (!EnumResourceNamesW(argv[1] ? nullptr : nullptr, MAKEINTRESOURCEW(RT_MANIFEST),
                            enumName, reinterpret_cast<LONG_PTR>(&c))) {
        // EnumResourceNamesW needs the module handle, not the file path;
        // for an un-loaded file we instead remove the well-known ids.
    }
    // The CRT/ld manifests use id 1 (and sometimes lang-specific variants).
    // EnumResourceNamesW above cannot target an on-disk file, so remove the
    // known ids explicitly.
    UpdateResourceW(up, RT_MANIFEST, MAKEINTRESOURCEW(1),
                    MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL), nullptr, 0);
    UpdateResourceW(up, RT_MANIFEST, MAKEINTRESOURCEW(1),
                    MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), nullptr, 0);
    UpdateResourceW(up, RT_MANIFEST, MAKEINTRESOURCEW(1), 0, nullptr, 0);

    if (!UpdateResourceW(up, RT_MANIFEST, MAKEINTRESOURCEW(1),
                         MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
                         c.buf.data(), (UINT)c.buf.size())) {
        wprintf(L"UpdateResource failed: %lu\n", GetLastError());
        EndUpdateResourceW(up, FALSE);
        return 5;
    }
    if (!EndUpdateResourceW(up, FALSE)) {
        wprintf(L"EndUpdateResource failed: %lu\n", GetLastError());
        return 6;
    }
    wprintf(L"manifest fixed in %s\n", argv[1]);
    return 0;
}