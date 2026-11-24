#pragma once

#include <d3d11.h>
#include <dxgi.h>

extern "C" {

HRESULT WINAPI DSRDLAA_D3D11CreateDevice(
    IDXGIAdapter* adapter,
    D3D_DRIVER_TYPE driverType,
    HMODULE software,
    UINT flags,
    const D3D_FEATURE_LEVEL* featureLevels,
    UINT featureLevelCount,
    UINT sdkVersion,
    ID3D11Device** device,
    D3D_FEATURE_LEVEL* featureLevel,
    ID3D11DeviceContext** immediateContext);

HRESULT WINAPI DSRDLAA_D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter* adapter,
    D3D_DRIVER_TYPE driverType,
    HMODULE software,
    UINT flags,
    const D3D_FEATURE_LEVEL* featureLevels,
    UINT featureLevelCount,
    UINT sdkVersion,
    const DXGI_SWAP_CHAIN_DESC* swapChainDesc,
    IDXGISwapChain** swapChain,
    ID3D11Device** device,
    D3D_FEATURE_LEVEL* featureLevel,
    ID3D11DeviceContext** immediateContext);

HRESULT WINAPI DSRDLAA_CreateDXGIFactory(REFIID riid, void** factory);
HRESULT WINAPI DSRDLAA_CreateDXGIFactory1(REFIID riid, void** factory);
HRESULT WINAPI DSRDLAA_CreateDXGIFactory2(UINT flags, REFIID riid, void** factory);
HRESULT WINAPI DSRDLAA_DXGIGetDebugInterface1(UINT flags, REFIID riid, void** debug);

}
