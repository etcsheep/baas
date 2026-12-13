#include "version_proxy.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

extern "C" {
    void* g_orig_GetFileVersionInfoA        = nullptr;
    void* g_orig_GetFileVersionInfoByHandle = nullptr;
    void* g_orig_GetFileVersionInfoExA      = nullptr;
    void* g_orig_GetFileVersionInfoExW      = nullptr;
    void* g_orig_GetFileVersionInfoSizeA    = nullptr;
    void* g_orig_GetFileVersionInfoSizeExA  = nullptr;
    void* g_orig_GetFileVersionInfoSizeExW  = nullptr;
    void* g_orig_GetFileVersionInfoSizeW    = nullptr;
    void* g_orig_GetFileVersionInfoW        = nullptr;
    void* g_orig_VerFindFileA               = nullptr;
    void* g_orig_VerFindFileW               = nullptr;
    void* g_orig_VerInstallFileA            = nullptr;
    void* g_orig_VerInstallFileW            = nullptr;
    void* g_orig_VerLanguageNameA           = nullptr;
    void* g_orig_VerLanguageNameW           = nullptr;
    void* g_orig_VerQueryValueA             = nullptr;
    void* g_orig_VerQueryValueW             = nullptr;
}

namespace {
    INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;
    HMODULE   g_realVersion = nullptr;

    BOOL CALLBACK InitVersionCallback(PINIT_ONCE, PVOID, PVOID*) {
        wchar_t sysDir[MAX_PATH] = {};
        UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (len == 0 || len >= MAX_PATH - 16) {
            return FALSE;
        }

        wchar_t dllPath[MAX_PATH] = {};
        lstrcpynW(dllPath, sysDir, MAX_PATH);
        if (dllPath[len - 1] != L'\\') {
            lstrcatW(dllPath, L"\\");
        }
        lstrcatW(dllPath, L"version.dll");

        g_realVersion = LoadLibraryW(dllPath);
        if (!g_realVersion) {
            return FALSE;
        }

        g_orig_GetFileVersionInfoA        = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoA"));
        g_orig_GetFileVersionInfoByHandle = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoByHandle"));
        g_orig_GetFileVersionInfoExA      = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoExA"));
        g_orig_GetFileVersionInfoExW      = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoExW"));
        g_orig_GetFileVersionInfoSizeA    = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoSizeA"));
        g_orig_GetFileVersionInfoSizeExA  = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoSizeExA"));
        g_orig_GetFileVersionInfoSizeExW  = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoSizeExW"));
        g_orig_GetFileVersionInfoSizeW    = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoSizeW"));
        g_orig_GetFileVersionInfoW        = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "GetFileVersionInfoW"));
        g_orig_VerFindFileA               = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "VerFindFileA"));
        g_orig_VerFindFileW               = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "VerFindFileW"));
        g_orig_VerInstallFileA            = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "VerInstallFileA"));
        g_orig_VerInstallFileW            = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "VerInstallFileW"));
        g_orig_VerLanguageNameA           = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "VerLanguageNameA"));
        g_orig_VerLanguageNameW           = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "VerLanguageNameW"));
        g_orig_VerQueryValueA             = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "VerQueryValueA"));
        g_orig_VerQueryValueW             = reinterpret_cast<void*>(GetProcAddress(g_realVersion, "VerQueryValueW"));

        return TRUE;
    }
}

extern "C" void EnsureVersionDllLoaded() {
    InitOnceExecuteOnce(&g_initOnce, InitVersionCallback, nullptr, nullptr);
}

void UnloadRealVersionDll() {
    if (g_realVersion) {
        FreeLibrary(g_realVersion);
        g_realVersion = nullptr;
    }
}
