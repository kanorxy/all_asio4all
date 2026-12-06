// update_manifest.cpp - replaces the RT_MANIFEST resource of a PE file with
// a manifest file, using the official Win32 update-resource API.
//
//   update_manifest.exe <target.exe|dll> <manifest.xml>
//
// Works on running files: the change lands on disk for the next launch.
#include <windows.h>
#include <stdio.h>
#include <string>

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        wprintf(L"usage: update_manifest <pe> <manifest.xml>\n");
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
    if (!ReadFile(f, &buf[0], size, &got, nullptr) || got != size) {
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
    // RT_MANIFEST = 24, name "1" (CREATEPROCESS_MANIFEST_RESOURCE_ID).
    if (!UpdateResourceW(up, RT_MANIFEST, L"1",
                         MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
                         buf.data(), size)) {
        wprintf(L"UpdateResource failed: %lu\n", GetLastError());
        EndUpdateResourceW(up, FALSE);
        return 5;
    }
    if (!EndUpdateResourceW(up, FALSE)) {
        wprintf(L"EndUpdateResource failed: %lu\n", GetLastError());
        return 6;
    }
    wprintf(L"manifest updated in %s\n", argv[1]);
    return 0;
}