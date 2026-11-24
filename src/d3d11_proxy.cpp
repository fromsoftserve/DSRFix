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

extern "C" HRESULT WINAPI D3D11CreateDevice(
    IDXGIAdapter* adapter, D3D_DRIVER_TYPE driverType, HMODULE software, UINT flags,
    const D3D_FEATURE_LEVEL* featureLevels, UINT featureLevelCount, UINT sdkVersion,
    ID3D11Device** device, D3D_FEATURE_LEVEL* featureLevel, ID3D11DeviceContext** immediateContext)
{
    auto function = Function<decltype(&DSRDLAA_D3D11CreateDevice)>("DSRDLAA_D3D11CreateDevice");
    return function ? function(adapter, driverType, software, flags, featureLevels, featureLevelCount,
        sdkVersion, device, featureLevel, immediateContext) : E_FAIL;
}

extern "C" HRESULT WINAPI D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter* adapter, D3D_DRIVER_TYPE driverType, HMODULE software, UINT flags,
    const D3D_FEATURE_LEVEL* featureLevels, UINT featureLevelCount, UINT sdkVersion,
    const DXGI_SWAP_CHAIN_DESC* swapChainDesc, IDXGISwapChain** swapChain,
    ID3D11Device** device, D3D_FEATURE_LEVEL* featureLevel, ID3D11DeviceContext** immediateContext)
{
    auto function = Function<decltype(&DSRDLAA_D3D11CreateDeviceAndSwapChain)>("DSRDLAA_D3D11CreateDeviceAndSwapChain");
    return function ? function(adapter, driverType, software, flags, featureLevels, featureLevelCount,
        sdkVersion, swapChainDesc, swapChain, device, featureLevel, immediateContext) : E_FAIL;
}
