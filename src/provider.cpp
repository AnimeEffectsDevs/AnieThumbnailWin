#include "anie_format.h"

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <new>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <thumbcache.h>

namespace {

// {D9D580C7-BAE4-47F2-85CC-FFC3DF900F84}
const CLSID kClsid = {0xD9D580C7, 0xBAE4, 0x47F2, {0x85, 0xCC, 0xFF, 0xC3, 0xDF, 0x90, 0x0F, 0x84}};
constexpr wchar_t kPartA[] = L"{D9D580C7-BAE4-47F2-85CC-FFC3DF900F84}";
constexpr wchar_t kExtension[] = L".anie";
constexpr wchar_t kThumbnailHandler[] = L"{e357fccd-a995-4576-b01f-234630154e96}";
constexpr wchar_t kProviderName[] = L"AnimeEffects .anie Thumbnail Provider";
constexpr std::size_t kMaxStreamBytes = 512ull * 1024ull * 1024ull;

HMODULE g_module = nullptr;
LONG g_objectCount = 0;

std::wstring GuidString() { return kPartA; }

std::wstring ModulePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(g_module, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0)
            return std::wstring();
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

HRESULT WriteValue(HKEY aRoot, const std::wstring& aSubKey, const wchar_t* aName, const wchar_t* aValue) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(
            aRoot,
            aSubKey.c_str(),
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_WRITE,
            nullptr,
            &key,
            nullptr
        ) != ERROR_SUCCESS)
        return E_FAIL;

    const DWORD byteCount = static_cast<DWORD>((std::wcslen(aValue) + 1) * sizeof(wchar_t));
    const LONG result = RegSetValueExW(
        key,
        aName,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(aValue),
        byteCount
    );
    RegCloseKey(key);
    return result == ERROR_SUCCESS ? S_OK : E_FAIL;
}

HRESULT RegisterUnder(HKEY aRoot, const std::wstring& aClassesPrefix) {
    if (!g_module)
        return E_FAIL;

    const std::wstring module = ModulePath();
    if (module.empty())
        return E_FAIL;

    const std::wstring clsid = GuidString();
    const std::wstring clsidKey = aClassesPrefix + L"CLSID\\" + clsid;

    HRESULT hr = WriteValue(aRoot, clsidKey, nullptr, kProviderName);
    if (FAILED(hr))
        return hr;
    hr = WriteValue(aRoot, clsidKey + L"\\InprocServer32", nullptr, module.c_str());
    if (FAILED(hr))
        return hr;
    hr = WriteValue(aRoot, clsidKey + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    if (FAILED(hr))
        return hr;

    const std::wstring handlerKey =
        aClassesPrefix + std::wstring(kExtension) + L"\\ShellEx\\" + kThumbnailHandler;
    return WriteValue(aRoot, handlerKey, nullptr, clsid.c_str());
}

HRESULT UnregisterUnder(HKEY aRoot, const std::wstring& aClassesPrefix) {
    const std::wstring clsid = GuidString();
    const std::wstring clsidKey = aClassesPrefix + L"CLSID\\" + clsid;
    const std::wstring handlerKey =
        aClassesPrefix + std::wstring(kExtension) + L"\\ShellEx\\" + kThumbnailHandler;

    RegDeleteTreeW(aRoot, clsidKey.c_str());
    RegDeleteTreeW(aRoot, handlerKey.c_str());
    return S_OK;
}

class Provider final : public IThumbnailProvider,
                       public IInitializeWithStream,
                       public IInitializeWithFile,
                       public IInitializeWithItem {
public:
    Provider() { InterlockedIncrement(&g_objectCount); }

    Provider(const Provider&) = delete;
    Provider& operator=(const Provider&) = delete;

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID aRiid, void** aPpv) override {
        if (!aPpv)
            return E_POINTER;
        *aPpv = nullptr;

        if (IsEqualIID(aRiid, IID_IUnknown) || IsEqualIID(aRiid, IID_IThumbnailProvider))
            *aPpv = static_cast<IThumbnailProvider*>(this);
        else if (IsEqualIID(aRiid, IID_IInitializeWithStream))
            *aPpv = static_cast<IInitializeWithStream*>(this);
        else if (IsEqualIID(aRiid, IID_IInitializeWithFile))
            *aPpv = static_cast<IInitializeWithFile*>(this);
        else if (IsEqualIID(aRiid, IID_IInitializeWithItem))
            *aPpv = static_cast<IInitializeWithItem*>(this);
        else
            return E_NOINTERFACE;

        AddRef();
        return S_OK;
    }

    IFACEMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }

    IFACEMETHODIMP_(ULONG) Release() override {
        const LONG remaining = InterlockedDecrement(&m_ref);
        if (remaining == 0)
            delete this;
        return static_cast<ULONG>(remaining);
    }

    // IInitializeWithStream
    IFACEMETHODIMP Initialize(IStream* aStream, DWORD /*aMode*/) override {
        m_data.clear();
        m_path.clear();
        m_ready = false;
        if (!aStream)
            return E_INVALIDARG;

        try {
            STATSTG stat = {};
            ULONGLONG expected = 0;
            if (SUCCEEDED(aStream->Stat(&stat, STATFLAG_NONAME)) && stat.cbSize.QuadPart > 0)
                expected = stat.cbSize.QuadPart;
            if (expected > kMaxStreamBytes)
                return E_FAIL;
            if (expected > 0)
                m_data.reserve(static_cast<std::size_t>(
                    std::min<ULONGLONG>(expected, 64ull * 1024ull * 1024ull)
                ));

            std::uint8_t buffer[64 * 1024];
            for (;;) {
                ULONG read = 0;
                const HRESULT hr = aStream->Read(buffer, static_cast<ULONG>(sizeof(buffer)), &read);
                if (FAILED(hr))
                    return hr;
                if (read == 0)
                    break;
                if (m_data.size() + read > kMaxStreamBytes) {
                    m_data.clear();
                    return E_FAIL;
                }
                m_data.insert(m_data.end(), buffer, buffer + read);
            }
        } catch (...) {
            m_data.clear();
            return E_OUTOFMEMORY;
        }

        if (m_data.empty())
            return E_FAIL;
        m_ready = true;
        return S_OK;
    }

    // IInitializeWithFile
    IFACEMETHODIMP Initialize(LPCWSTR aFilePath, DWORD /*aMode*/) override {
        m_data.clear();
        m_ready = false;
        m_path.clear();
        if (!aFilePath || !*aFilePath)
            return E_INVALIDARG;

        try {
            m_path.assign(aFilePath);
        } catch (...) {
            return E_OUTOFMEMORY;
        }
        return LoadPath();
    }

    // IInitializeWithItem
    IFACEMETHODIMP Initialize(IShellItem* aItem, DWORD /*aMode*/) override {
        m_data.clear();
        m_ready = false;
        m_path.clear();
        if (!aItem)
            return E_INVALIDARG;

        PWSTR filesystemPath = nullptr;
        if (SUCCEEDED(aItem->GetDisplayName(SIGDN_FILESYSPATH, &filesystemPath)) && filesystemPath) {
            try {
                m_path.assign(filesystemPath);
            } catch (...) {
                CoTaskMemFree(filesystemPath);
                return E_OUTOFMEMORY;
            }
            CoTaskMemFree(filesystemPath);
            const HRESULT hr = LoadPath();
            if (SUCCEEDED(hr))
                return hr;
        }

        IStream* stream = nullptr;
        if (SUCCEEDED(aItem->BindToHandler(nullptr, BHID_Stream, IID_PPV_ARGS(&stream))) && stream) {
            const HRESULT hr = Initialize(stream, STGM_READ);
            stream->Release();
            return hr;
        }
        return E_FAIL;
    }

    // IThumbnailProvider
    IFACEMETHODIMP GetThumbnail(UINT aCx, HBITMAP* aBitmap, WTS_ALPHATYPE* aAlphaType) override {
        if (!aBitmap || !aAlphaType)
            return E_POINTER;
        *aBitmap = nullptr;
        *aAlphaType = WTSAT_UNKNOWN;
        if (aCx == 0)
            return E_INVALIDARG;

        try {
            if (!m_ready && !m_path.empty() && FAILED(LoadPath()))
                return E_FAIL;
            if (!m_ready)
                return E_FAIL;

            std::vector<std::uint8_t> pixels;
            int width = 0;
            int height = 0;
            if (!anie::RenderThumbnail(m_data.data(), m_data.size(), static_cast<int>(aCx), pixels, width, height))
                return E_FAIL;

            HBITMAP bitmap = CreateBitmapFromBgra(pixels, width, height);
            if (!bitmap)
                return E_OUTOFMEMORY;

            *aBitmap = bitmap;
            *aAlphaType = WTSAT_ARGB;
            return S_OK;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

private:
    ~Provider() { InterlockedDecrement(&g_objectCount); }

    HRESULT LoadPath() {
        if (m_path.empty())
            return E_FAIL;
        m_data.clear();
        m_ready = false;
        if (!anie::ReadFileBytes(m_path.c_str(), m_data))
            return E_FAIL;
        m_ready = true;
        return S_OK;
    }

    static HBITMAP CreateBitmapFromBgra(const std::vector<std::uint8_t>& aPixels, int aWidth, int aHeight) {
        if (aWidth <= 0 || aHeight <= 0 ||
            aPixels.size() != static_cast<std::size_t>(aWidth) * static_cast<std::size_t>(aHeight) * 4u)
            return nullptr;

        BITMAPV5HEADER header = {};
        header.bV5Size = sizeof(header);
        header.bV5Width = aWidth;
        header.bV5Height = -aHeight;
        header.bV5Planes = 1;
        header.bV5BitCount = 32;
        header.bV5Compression = BI_BITFIELDS;
        header.bV5RedMask = 0x00FF0000;
        header.bV5GreenMask = 0x0000FF00;
        header.bV5BlueMask = 0x000000FF;
        header.bV5AlphaMask = 0xFF000000;

        void* bits = nullptr;
        HBITMAP bitmap = CreateDIBSection(
            nullptr,
            reinterpret_cast<BITMAPINFO*>(&header),
            DIB_RGB_COLORS,
            &bits,
            nullptr,
            0
        );
        if (!bitmap)
            return nullptr;
        if (!bits) {
            DeleteObject(bitmap);
            return nullptr;
        }
        std::memcpy(bits, aPixels.data(), aPixels.size());
        return bitmap;
    }

    LONG m_ref = 1;
    std::vector<std::uint8_t> m_data;
    std::wstring m_path;
    bool m_ready = false;
};

class Factory final : public IClassFactory {
public:
    Factory() { InterlockedIncrement(&g_objectCount); }
    Factory(const Factory&) = delete;
    Factory& operator=(const Factory&) = delete;

    IFACEMETHODIMP QueryInterface(REFIID aRiid, void** aPpv) override {
        if (!aPpv)
            return E_POINTER;
        *aPpv = nullptr;
        if (!IsEqualIID(aRiid, IID_IUnknown) && !IsEqualIID(aRiid, IID_IClassFactory))
            return E_NOINTERFACE;
        *aPpv = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }

    IFACEMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }

    IFACEMETHODIMP_(ULONG) Release() override {
        const LONG remaining = InterlockedDecrement(&m_ref);
        if (remaining == 0)
            delete this;
        return static_cast<ULONG>(remaining);
    }

    IFACEMETHODIMP CreateInstance(IUnknown* aOuter, REFIID aRiid, void** aPpv) override {
        if (!aPpv)
            return E_POINTER;
        *aPpv = nullptr;
        if (aOuter)
            return CLASS_E_NOAGGREGATION;

        Provider* provider = new (std::nothrow) Provider();
        if (!provider)
            return E_OUTOFMEMORY;
        const HRESULT hr = provider->QueryInterface(aRiid, aPpv);
        provider->Release();
        return hr;
    }

    IFACEMETHODIMP LockServer(BOOL aLock) override {
        if (aLock)
            InterlockedIncrement(&g_objectCount);
        else
            InterlockedDecrement(&g_objectCount);
        return S_OK;
    }

private:
    ~Factory() { InterlockedDecrement(&g_objectCount); }
    LONG m_ref = 1;
};

} // namespace

BOOL APIENTRY DllMain(HMODULE aModule, DWORD aReason, LPVOID /*aReserved*/) {
    if (aReason == DLL_PROCESS_ATTACH) {
        g_module = aModule;
        DisableThreadLibraryCalls(aModule);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return InterlockedCompareExchange(&g_objectCount, 0, 0) == 0 ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID aClsid, REFIID aRiid, void** aPpv) {
    if (!aPpv)
        return E_POINTER;
    *aPpv = nullptr;
    if (!IsEqualCLSID(aClsid, kClsid))
        return CLASS_E_CLASSNOTAVAILABLE;
    if (!IsEqualIID(aRiid, IID_IUnknown) && !IsEqualIID(aRiid, IID_IClassFactory))
        return E_NOINTERFACE;

    Factory* factory = new (std::nothrow) Factory();
    if (!factory)
        return E_OUTOFMEMORY;
    *aPpv = factory;
    return S_OK;
}

STDAPI DllRegisterServer() { return RegisterUnder(HKEY_CLASSES_ROOT, L""); }

STDAPI DllUnregisterServer() { return UnregisterUnder(HKEY_CLASSES_ROOT, L""); }

STDAPI DllInstall(BOOL aInstall, PCWSTR aCommandLine) {
    const bool perUser = aCommandLine && (_wcsicmp(aCommandLine, L"user") == 0);
    if (perUser) {
        return aInstall ? RegisterUnder(HKEY_CURRENT_USER, L"Software\\Classes\\")
                        : UnregisterUnder(HKEY_CURRENT_USER, L"Software\\Classes\\");
    }
    return aInstall ? DllRegisterServer() : DllUnregisterServer();
}
