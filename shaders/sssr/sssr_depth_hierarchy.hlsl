// DSR SSSR (DX11 / cs_5_0): depth hierarchy for the FidelityFX SSSR traversal.
// Replaces ffx_sssr_depth_downsample.h (single-pass SPD needs UAV arrays and wave ops, which D3D11.0 lacks) with one
// dispatch per mip. Same result: mip 0 = copy of the scene depth, mip n = min of the 2x2 footprint in mip n-1
// (non-inverted depth: min = closest). Odd source edges fold the extra row/column in, so no occluder is dropped.

Texture2D<float>   Src : register(t0);   // CopyCS: scene depth (R24_UNORM_X8)  ReduceCS: hierarchy mip n-1
Texture2D<float2>  Motion : register(t1); // CopyMaskCS: the game's TAA object-motion buffer (x >= 1 = static)
RWTexture2D<float> Dst : register(u0);   // hierarchy mip n

[numthreads(8, 8, 1)]
void CopyCS(uint2 id : SV_DispatchThreadID)
{
    uint w, h;
    Dst.GetDimensions(w, h);
    if (id.x < w && id.y < h)
        Dst[id] = Src.Load(int3(id, 0));
}

// DSR: characters (and anything else the game animates) are written as the far plane, so they never occlude a ray:
// floor rays pass behind the player instead of being rejected as thickness misses (ER's SsrTraceCharacters=0). They
// are also classified as background (no rays; classify gives them their own probe radiance).
[numthreads(8, 8, 1)]
void CopyMaskCS(uint2 id : SV_DispatchThreadID)
{
    uint w, h;
    Dst.GetDimensions(w, h);
    if (id.x < w && id.y < h)
        Dst[id] = Motion.Load(int3(id, 0)).x < 1.0 ? 1.0 : Src.Load(int3(id, 0));
}

[numthreads(8, 8, 1)]
void ReduceCS(uint2 id : SV_DispatchThreadID)
{
    uint w, h, sw, sh;
    Dst.GetDimensions(w, h);
    Src.GetDimensions(sw, sh);
    if (id.x >= w || id.y >= h)
        return;
    int2 s = int2(id) * 2;
    float d = min(min(Src.Load(int3(s, 0)), Src.Load(int3(s + int2(1, 0), 0))),
                  min(Src.Load(int3(s + int2(0, 1), 0)), Src.Load(int3(s + int2(1, 1), 0))));
    bool lastX = id.x == w - 1 && (sw & 1);
    bool lastY = id.y == h - 1 && (sh & 1);
    if (lastX)
        d = min(d, min(Src.Load(int3(s + int2(2, 0), 0)), Src.Load(int3(s + int2(2, 1), 0))));
    if (lastY)
        d = min(d, min(Src.Load(int3(s + int2(0, 2), 0)), Src.Load(int3(s + int2(1, 2), 0))));
    if (lastX && lastY)
        d = min(d, Src.Load(int3(s + int2(2, 2), 0)));
    Dst[id] = d;
}
