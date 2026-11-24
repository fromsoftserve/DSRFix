#pragma once
// Far-cascade cache: the two D3D passes (capture a finished atlas quadrant, restore it reprojected). No hooks and no
// game knowledge in here, so tools/suncache_test runs the same code on WARP. Used by src/sun_cache.cpp.

#include <d3d11.h>
#include <string>
#include <wrl/client.h>

#include "sun_cache_math.h"

namespace suncache
{
class Passes
{
public:
    // Compiles the shaders and creates the states. Call once (any thread; device calls only). false + error text.
    bool Create(ID3D11Device* device, std::string* error);
    bool Ready() const { return m_ready; }
    void Release();

    // A cache texture (R32_FLOAT, size x size) for a cascade; recreated when the size changes. Device calls only.
    bool EnsureCache(ID3D11Device* device, unsigned cascade, UINT size);
    UINT CacheSize(unsigned cascade) const { return m_cache[cascade & 3].size; }
    ID3D11ShaderResourceView* CacheSrv(unsigned cascade) const { return m_cache[cascade & 3].srv.Get(); }
    void DropCache(unsigned cascade);

    // Copies size x size texels of the atlas starting at (x, y) (hardware texels) into the cascade's cache.
    // The atlas must not be bound as a depth target when this runs: the caller's render targets and viewports are
    // saved, replaced (cache as RT0, no depth) and put back with the context's own calls.
    // setViewports: false leaves the viewport restore to the caller (hooked contexts that keep their own copy).
    bool Capture(ID3D11DeviceContext* context, ID3D11ShaderResourceView* atlas, unsigned cascade, UINT x, UINT y);

    // Draws the cascade's cache into the bound depth target over `rect` (hardware x, y, w, h of the quadrant; the
    // caller's viewport must already cover exactly that rect). Depth test LESS_EQUAL, depth write on, no colour.
    // Only shaders, IA layout/topology, PS cb0/t0, depth-stencil, rasterizer and blend state are touched and put back.
    bool Restore(ID3D11DeviceContext* context, unsigned cascade, const math::Reproj& reproj, const float rect[4],
        float slackTexels, float bias, float continuity);

private:
    struct Cache
    {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        UINT size = 0;
    };
    struct Saved;
    void Save(ID3D11DeviceContext* context, Saved& s);
    void Put(ID3D11DeviceContext* context, Saved& s);
    bool Upload(ID3D11DeviceContext* context, const void* constants);

    bool m_ready = false;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_psCapture, m_psRestore;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_depthWrite, m_depthOff;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_rs;
    Microsoft::WRL::ComPtr<ID3D11BlendState> m_noColor, m_opaque;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb;
    Cache m_cache[4];
};
}
