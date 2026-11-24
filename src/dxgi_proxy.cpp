#include "proxy_api.h"

#include <windows.h>
#include <filesystem>

namespace
{
HMODULE Core()
{
    static HMODULE module = []()
    {
        wchar_t path[MAX_PATH]{};
        HMODULE self{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&Core), &self);
        GetModuleFileNameW(self, path, MAX_PATH);
        std::filesystem::path core(path);
        core.replace_filename(L"dsr_dlaa.dll");
        return LoadLibraryW(core.c_str());
    }();
    return module;
}

template<typename T>
T Function(const char* name)
{
    return reinterpret_cast<T>(GetProcAddress(Core(), name));
}
}

extern "C" HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** factory)
{
    auto function = Function<decltype(&DSRDLAA_CreateDXGIFactory)>("DSRDLAA_CreateDXGIFactory");
    return function ? function(riid, factory) : E_FAIL;
}

extern "C" HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** factory)
{
    auto function = Function<decltype(&DSRDLAA_CreateDXGIFactory1)>("DSRDLAA_CreateDXGIFactory1");
    return function ? function(riid, factory) : E_FAIL;
}

extern "C" HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID riid, void** factory)
{
    auto function = Function<decltype(&DSRDLAA_CreateDXGIFactory2)>("DSRDLAA_CreateDXGIFactory2");
    return function ? function(flags, riid, factory) : E_FAIL;
}

extern "C" HRESULT WINAPI DXGIGetDebugInterface1(UINT flags, REFIID riid, void** debug)
{
    auto function = Function<decltype(&DSRDLAA_DXGIGetDebugInterface1)>("DSRDLAA_DXGIGetDebugInterface1");
    return function ? function(flags, riid, debug) : E_FAIL;
}
