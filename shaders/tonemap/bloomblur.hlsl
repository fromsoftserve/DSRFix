// Substitute for FRPG_Fil_Bloom (DXBC dbab53bbed4e50a4ccee7144beac236d; FRPG_Fil_Sfx_Glow_Blur ships the same
// bytecode, so the DLL binds this only on the draws it traced into the bloom ColAdj reads), [Bloom] Mode=1 only.
//
// Vanilla: 15 taps, o = sum_i c[38+i] * t0.Sample(uv + c[22+i].xy); the CPU fills offsets / weights (one axis per
// draw, two draws: horizontal then vertical). The kernel is defined in texels of the bloom texture, so its width
// on screen shrinks as the bloom texture grows with the resolution (PTDE: 1024x720 internal -> 128x90 bloom
// texture; DSR at 1440p: 320x180).
//
// This pass refits the game's own kernel as a Gaussian and widens it:
//   gain  = sum_i w_i                      (per channel: the kernel's total weight is kept)
//   sigma = sqrt(sum_i w_i |o_i|^2 / sum_i w_i), measured in texels of t0 along the kernel axis
//   out   = gain * normalised Gaussian(sigma * k), k = dot(axis^2, gScale)
// gScale = per-axis width factor (bloom texture size / PTDE's 1/8 of RefWidth x RefHeight, times Radius).
// If the constants don't describe a usable 1-axis kernel it falls back to the vanilla 15-tap sum.
cbuffer Globals : register(b0)
{
    float4 c[72];
};

cbuffer BlurParams : register(b1)
{
    float2 gScale;
    float2 gPad;
};

Texture2D t0 : register(t0);
SamplerState s0 : register(s0);

static const int kTaps = 48; // per side; spacing adapts to the width

float4 main(float4 pos : SV_Position, float4 v1 : TEXCOORD1) : SV_Target
{
    float4 gain = 0.0;
    float sw = 0.0, m2 = 0.0, maxO = 0.0;
    float2 axis = 0.0;
    [unroll] for (int i = 0; i < 15; ++i)
    {
        float2 o = c[22 + i].xy;
        float4 w = c[38 + i];
        gain += w;
        sw += w.x;
        float oo = dot(o, o);
        m2 += w.x * oo;
        if (oo > maxO)
        {
            maxO = oo;
            axis = o;
        }
    }
    float w0, h0;
    t0.GetDimensions(w0, h0);
    float2 texel = float2(1.0 / w0, 1.0 / h0);
    axis *= rsqrt(max(maxO, 1e-20));
    float2 stepUv = axis * texel;                       // one texel along the kernel axis, in uv
    float sigma = sqrt(m2 / max(sw, 1e-20)) / max(length(stepUv), 1e-20) * dot(axis * axis, gScale);

    [branch] if (!(sw > 1e-6 && sigma > 0.25 && sigma < 64.0))
    {
        float4 r = 0.0;
        [unroll] for (int j = 0; j < 15; ++j)
            r += c[38 + j] * t0.Sample(s0, v1.xy + c[22 + j].xy);
        return r;
    }

    float spacing = 3.0 * sigma / kTaps;                // taps cover +-3 sigma
    float k = -0.5 / (sigma * sigma);
    float4 acc = t0.SampleLevel(s0, v1.xy, 0.0);
    float norm = 1.0;
    [loop] for (int t = 1; t <= kTaps; ++t)
    {
        float x = t * spacing;
        float w = exp(x * x * k);
        float2 d = stepUv * x;
        acc += w * (t0.SampleLevel(s0, v1.xy + d, 0.0) + t0.SampleLevel(s0, v1.xy - d, 0.0));
        norm += 2.0 * w;
    }
    return gain * (acc / norm);
}
