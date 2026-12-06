// probe6.cpp - does the activation context actually pull comctl32 v6?
#include <windows.h>
#include <stdio.h>

struct ActCtxInfo {
    DWORD   cbSize;
    LPCWSTR lpAssemblyDirectory;
    LPCWSTR lpResourceName;
    LPCWSTR lpApplicationName;
    HMODULE hModule;
    DWORD   Flags;
    BYTE*   pManifestBuffer;
    ULONG   cbManifestBuffer;
    ULONG   cbManifestBufferOwner;
    void*   pfnRefActCtx;
};

static const wchar_t kManifest[] =
    L"<assembly xmlns='urn:schemas-microsoft-com:asm.v1' manifestVersion='1.0'>\n"
    L"  <dependency>\n"
    L"    <dependentAssembly>\n"
    L"      <assemblyIdentity type='win32' "
    L"name='Microsoft.Windows.Common-Controls' version='6.0.0.0' "
    L"processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'/>\n"
    L"    </dependentAssembly>\n"
    L"  </dependency>\n"
    L"</assembly>\n";

static BYTE g_buf[sizeof(kManifest)];

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    typedef HANDLE(*PFNCreate)(ActCtxInfo*);
    typedef BOOL(*PFNActivate)(HANDLE, ULONG_PTR*);
    auto create = reinterpret_cast<PFNCreate>(
        GetProcAddress(kb, "CreateActCtxW"));
    auto activate = reinterpret_cast<PFNActivate>(
        GetProcAddress(kb, "ActivateActCtx"));
    printf("CreateActCtxW=%p ActivateActCtx=%p sizeof(ActCtxInfo)=%zu\n",
           (void*)create, (void*)activate, sizeof(ActCtxInfo));
    if (!create || !activate) return 2;

    memcpy(g_buf, kManifest, sizeof(kManifest));
    // Try cbSize=80 (the real CREATEACTCTXW size on x64 with padding).
    ActCtxInfo cci = {};
    cci.cbSize = 80;  // NOT sizeof(cci), which is 72
    cci.pManifestBuffer = g_buf;
    cci.cbManifestBuffer = sizeof(kManifest);
    cci.cbManifestBufferOwner = sizeof(kManifest);

    HANDLE ctx = create(&cci);
    printf("CreateActCtxW -> %p err=%lu\n", (void*)ctx, GetLastError());
    if (!ctx) return 3;

    ULONG_PTR cookie = 0;
    BOOL ok = activate(ctx, &cookie);
    printf("ActivateActCtx -> %d err=%lu\n", ok, GetLastError());
    if (!ok) return 4;

    // What does comctl32 resolve to now?
    HMODULE cc = LoadLibraryW(L"comctl32.dll");
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(cc, path, MAX_PATH);
    printf("comctl32 -> %ls\n", path);

    // Baseline without the context for comparison.
    DeactivateActCtx(0, cookie);
    HMODULE cc2 = LoadLibraryExW(L"comctl32.dll", nullptr,
                                 DONT_RESOLVE_DLL_REFERENCES);
    if (cc2) {
        GetModuleFileNameW(cc2, path, MAX_PATH);
        printf("comctl32 (no actctx) -> %ls\n", path);
    }
    return 0;
}