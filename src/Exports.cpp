// Exports.cpp - flat ASIO entry points plus COM registration.
//
// ASIO hosts do not use COM to find a driver: they read
// HKLM\SOFTWARE\ASIO\<DriverName> for a CLSID, then create that CLSID, then
// call the flat ASIOInit() export from the same DLL. Both paths must work.
#include "AsioDriver.h"
#include <windows.h>
#include <cstring>
#include <new>

using namespace new_asio;

// {6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}
static const GUID kClsid =
    {0x6E1B4C7A, 0x2D93, 0x4A18, {0x8F, 0x35, 0xC2, 0x71, 0x9B, 0x4E, 0x60, 0xD8}};

static const wchar_t* kClsidString = L"{6E1B4C7A-2D93-4A18-8F35-C2719B4E60D8}";
static const wchar_t* kDriverName  = L"new_ASIO";

static HINSTANCE g_hInstance = nullptr;
static LONG g_objectCount = 0;
static AsioDriver* g_driver = nullptr;
static CRITICAL_SECTION g_lock;

struct ASIODriverInfo {
    long asioVersion;
    long driverVersion;
    char name[32];
    char errorMessage[124];
    void* sysRef;
};

extern "C" {

__declspec(dllexport) ASIOBool ASIOInit(ASIODriverInfo* info) {
    if (!info) return ASIOFalse;

    if (!g_driver) {
        EnterCriticalSection(&g_lock);
        if (!g_driver) g_driver = new (std::nothrow) AsioDriver();
        LeaveCriticalSection(&g_lock);
    }
    if (!g_driver) return ASIOFalse;

    info->asioVersion = 2;
    info->driverVersion = g_driver->getDriverVersion();
    g_driver->getDriverName(info->name);
    info->errorMessage[0] = '\0';
    info->sysRef = nullptr;

    return g_driver->init(nullptr);
}

__declspec(dllexport) void ASIOExit(void) {
    EnterCriticalSection(&g_lock);
    if (g_driver) {
        g_driver->stop();
        delete g_driver;
        g_driver = nullptr;
    }
    LeaveCriticalSection(&g_lock);
}

__declspec(dllexport) ASIOError ASIOStart(void) {
    return g_driver ? g_driver->start() : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOStop(void) {
    return g_driver ? g_driver->stop() : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOGetChannels(long* numInputChannels, long* numOutputChannels) {
    return g_driver ? g_driver->getChannels(numInputChannels, numOutputChannels) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOGetLatencies(long* inputLatency, long* outputLatency) {
    return g_driver ? g_driver->getLatencies(inputLatency, outputLatency) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOGetBufferSize(long* minSize, long* maxSize,
                                                  long* preferredSize, long* granularity) {
    return g_driver ? g_driver->getBufferSize(minSize, maxSize, preferredSize, granularity)
                    : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOCanSampleRate(ASIOSampleRate sampleRate) {
    return g_driver ? g_driver->canSampleRate(sampleRate) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOGetSampleRate(ASIOSampleRate* sampleRate) {
    return g_driver ? g_driver->getSampleRate(sampleRate) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOSetSampleRate(ASIOSampleRate sampleRate) {
    return g_driver ? g_driver->setSampleRate(sampleRate) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOGetClockSources(ASIOClockSource* clocks, long* numSources) {
    return g_driver ? g_driver->getClockSources(clocks, numSources) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOSetClockSource(long reference) {
    return g_driver ? g_driver->setClockSource(reference) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOGetSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) {
    return g_driver ? g_driver->getSamplePosition(sPos, tStamp) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOGetChannelInfo(ASIOChannelInfo* info) {
    return g_driver ? g_driver->getChannelInfo(info) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOCreateBuffers(ASIOBufferInfo* bufferInfos, long numChannels,
                                                  long bufferSize, ASIOCallbacks* callbacks) {
    return g_driver ? g_driver->createBuffers(bufferInfos, numChannels, bufferSize, callbacks)
                    : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIODisposeBuffers(void) {
    return g_driver ? g_driver->disposeBuffers() : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOControlPanel(void) {
    return g_driver ? g_driver->controlPanel() : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOFuture(long selector, void* opt) {
    return g_driver ? g_driver->future(selector, opt) : ASE_NotPresent;
}

__declspec(dllexport) ASIOError ASIOOutputReady(void) {
    return g_driver ? g_driver->outputReady() : ASE_NotPresent;
}

} // extern "C"

// ---------------------------------------------------------------- COM

class ClassFactory : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&ref_));
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = static_cast<ULONG>(InterlockedDecrement(&ref_));
        if (n == 0) delete this;
        return n;
    }

    // JUCE (and therefore TONE3000 and most modern hosts) does:
    //   CoGetClassObject(clsid, ..., IID_IClassFactory, &cf)
    //   cf->CreateInstance(0, clsid, &asioObject)
    // It passes the CLSID itself as the interface id, not IID_IUnknown.
    // Accepting only IID_IUnknown here makes the host report "No such device"
    // even though the driver is registered and loads fine.
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        if (!ppv) return E_POINTER;

        AsioDriver* drv = new (std::nothrow) AsioDriver();
        if (!drv) return E_OUTOFMEMORY;

        if (IsEqualIID(riid, kClsid) || IsEqualIID(riid, IID_IUnknown)) {
            *ppv = static_cast<IASIO*>(drv);
            drv->AddRef();
            return S_OK;
        }

        *ppv = nullptr;
        drv->Release();
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_objectCount);
        else InterlockedDecrement(&g_objectCount);
        return S_OK;
    }

private:
    LONG ref_ = 1;
};

extern "C" __declspec(dllexport) HRESULT DllGetClassObject(REFCLSID rclsid, REFIID riid,
                                                           void** ppv) {
    if (!ppv) return E_POINTER;
    if (!IsEqualCLSID(rclsid, kClsid)) return CLASS_E_CLASSNOTAVAILABLE;
    ClassFactory* f = new (std::nothrow) ClassFactory();
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    if (FAILED(hr)) delete f;
    return hr;
}

extern "C" __declspec(dllexport) HRESULT DllCanUnloadNow(void) {
    return g_objectCount == 0 ? S_OK : S_FALSE;
}

// ---------------------------------------------------------------- registration

static LONG WriteRegString(HKEY root, const wchar_t* subkey, const wchar_t* name,
                           const wchar_t* value) {
    HKEY key = nullptr;
    LONG r = RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    if (r != ERROR_SUCCESS) return r;
    r = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value),
                       static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return r;
}

extern "C" __declspec(dllexport) HRESULT DllRegisterServer(void) {
    wchar_t dllPath[MAX_PATH];
    if (!GetModuleFileNameW(g_hInstance, dllPath, MAX_PATH)) return E_FAIL;

    std::wstring clsidKey = std::wstring(L"CLSID\\") + kClsidString;
    LONG r = WriteRegString(HKEY_CLASSES_ROOT, clsidKey.c_str(), nullptr, kDriverName);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);

    std::wstring inprocKey = clsidKey + L"\\InprocServer32";
    r = WriteRegString(HKEY_CLASSES_ROOT, inprocKey.c_str(), nullptr, dllPath);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    r = WriteRegString(HKEY_CLASSES_ROOT, inprocKey.c_str(), L"ThreadingModel", L"Both");
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);

    std::wstring asioKey = std::wstring(L"SOFTWARE\\ASIO\\") + kDriverName;
    r = WriteRegString(HKEY_LOCAL_MACHINE, asioKey.c_str(), L"CLSID", kClsidString);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    r = WriteRegString(HKEY_LOCAL_MACHINE, asioKey.c_str(), L"Description", kDriverName);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);

    return S_OK;
}

extern "C" __declspec(dllexport) HRESULT DllUnregisterServer(void) {
    std::wstring clsidKey = std::wstring(L"CLSID\\") + kClsidString;
    RegDeleteTreeW(HKEY_CLASSES_ROOT, clsidKey.c_str());

    std::wstring asioKey = std::wstring(L"SOFTWARE\\ASIO\\") + kDriverName;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, asioKey.c_str());

    return S_OK;
}

// ---------------------------------------------------------------- DllMain

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        g_hInstance = module;
        InitializeCriticalSection(&g_lock);
        DisableThreadLibraryCalls(module);
        break;
    case DLL_PROCESS_DETACH:
        if (g_driver) {
            g_driver->stop();
            delete g_driver;
            g_driver = nullptr;
        }
        DeleteCriticalSection(&g_lock);
        break;
    }
    return TRUE;
}
