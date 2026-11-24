// [Dof] Autofocus=1: focus distance from the scene depth at the screen centre, smoothed over time, entirely on the
// GPU (no readback). One 8x8 group, dispatched by src/dof.cpp once per frame just before the first DoF draw that has
// the depth bound (FRPG_Fil_Dof_NearRate t1, else the composite's t5), with that draw's cb0 (c8) at b0.
//
// Depth: the game's depth texel d (standard Z, 1 = far plane / sky) is linearised exactly as the DoF programs do:
//   dist = c8.y * c8.x / (d * (c8.x - c8.y) + c8.y)       (= zr * c8.y, the DofBank's metres)
// Target: the harmonic mean of the distance over a 32x32 grid in a centred square of AutofocusRegion x screen height
// (1/dist averages toward the nearest surfaces; sky samples, d >= 1, are left out). No valid sample = AutofocusMax.
// Smoothing: F += (clamp(target, min, max) - F) * (1 - exp(-speed * dt)); speed 0 = no smoothing. State u0 (1x1):
//   x = smoothed focus F, y = this frame's target, z = valid sample count, w = 1 once initialised.
cbuffer Globals : register(b0)
{
    float4 c[16];
};

cbuffer AfParams : register(b1)
{
    float gDt;      // seconds since the last update (clamped on the CPU)
    float gSpeed;   // AutofocusSpeed (1/s); 0 = instant
    float gRegion;  // AutofocusRegion: side of the centred square, fraction of the screen height
    float gMin;     // AutofocusMin (m)
    float gMax;     // AutofocusMax (m)
    float gReset;   // 1 = jump to the target (first use, re-enable)
    float2 gPad;
};

Texture2D<float> tDepth : register(t0);
RWTexture2D<float4> uState : register(u0);

groupshared float sInv[64];
groupshared float sCnt[64];

[numthreads(8, 8, 1)] void main(uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    uint w, h;
    tDepth.GetDimensions(w, h);
    const float side = clamp(gRegion, 0.0, 1.0) * h;
    const float2 centre = float2(w, h) * 0.5;
    float inv = 0.0, cnt = 0.0;
    [unroll] for (uint j = 0; j < 4; ++j)
        [unroll] for (uint i = 0; i < 4; ++i)
        {
            float2 g = (float2(gtid.x * 4 + i, gtid.y * 4 + j) + 0.5) / 32.0 - 0.5;
            int2 p = int2(clamp(centre + g * side, 0.0, float2(w - 1, h - 1)));
            float d = tDepth.Load(int3(p, 0));
            if (d < 1.0)
            {
                float dist = c[8].y * c[8].x / (d * (c[8].x - c[8].y) + c[8].y);
                if (dist > 1e-4)
                {
                    inv += 1.0 / dist;
                    cnt += 1.0;
                }
            }
        }
    sInv[gi] = inv;
    sCnt[gi] = cnt;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = 32; s > 0; s >>= 1)
    {
        if (gi < s)
        {
            sInv[gi] += sInv[gi + s];
            sCnt[gi] += sCnt[gi + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (gi == 0)
    {
        float target = sCnt[0] > 0.0 ? sCnt[0] / max(sInv[0], 1e-20) : gMax;
        target = clamp(target, gMin, gMax);
        float4 prev = uState[uint2(0, 0)];
        float f;
        if (gReset > 0.5 || !(prev.w > 0.5) || !(prev.x > 0.0) || gSpeed <= 0.0)
            f = target;
        else
            f = prev.x + (target - prev.x) * (1.0 - exp(-gSpeed * gDt));
        uState[uint2(0, 0)] = float4(f, target, sCnt[0], 1.0);
    }
}
