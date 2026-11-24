// Harness self-test: reads the fixture depth (D32 via R32_FLOAT SRV) and normals (R16G16B16A16_FLOAT) the way the RC
// passes will, and writes them back raw so the harness can confirm the upload formats round-trip bit for bit.
cbuffer Size : register(b0) { uint2 g_size; uint2 g_pad; };
Texture2D<float> g_depth : register(t0);
Texture2D<float4> g_normals : register(t1);
RWByteAddressBuffer g_out : register(u0); // per pixel: depth bits, (nx | ny << 16), (nz | w << 16)

[numthreads(8, 8, 1)]
void CS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= g_size))
        return;
    uint i = id.y * g_size.x + id.x;
    float d = g_depth.Load(int3(id.xy, 0));
    float4 n = g_normals.Load(int3(id.xy, 0));
    uint4 h = f32tof16(n);
    g_out.Store3(12u * i, uint3(asuint(d), h.x | (h.y << 16), h.z | (h.w << 16)));
}
