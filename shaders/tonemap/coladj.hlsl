// Substitute for FRPG_Fil_HDR_PBL_ColAdj (DXBC ac68bbadfa6bb64ba08b383cc33ac017), the game's final tonemap pass.
// Same inputs, slots, $Globals layout and output as the shipped program, plus our cbuffer at b1:
//   gCurve 0 = the vanilla switch on cb0[57].x (Hable / Reinhard / extended Reinhard / magenta), written to compile
//              to the same instruction sequence as the shipped asm (analysis/HDR_PBL_ColAdj.dxbc.txt). The offline
//              test (tools/tonemap_test) proves it bit-exact against the shipped bytecode on hardware and WARP.
//   gCurve 1 = GT7 (Polyphony Digital's GT7 tone mapping sample, MIT, SDR path) on the exposed scene, in linear
//              Rec.2020. Everything before (bloom / shaft compose, the game's exposure key / clamp(adapted)) and
//              after (saturate, pow 1/2.2, ToneCorrect colour matrix, grain overlay, alpha luma) is the vanilla code.
// The DLL binds this only while dsr_tonemap.ini Curve=1; Curve=0 keeps the game's own program bound.
// PTDE_BLOOM permutation (g_tmColAdjBloomPS, bound while [Bloom] Mode=1): the bloom is NOT added to the linear scene
// before exposure; it is added after the curve, saturate and pow(1/2.2), in display space, before the ToneCorrect
// matrix, exactly where PTDE's FRPG_Fil_HDR_ColAdj adds it. Its weight is lerp(c56.x, c71.y, bloom.a) * gPad.x, with
// gPad.x = Strength / m_dbgBloomStrengthMultiplier (the DLL undoes the engine's hidden x0.16). The bloom texture then
// holds display-space values (the Mode=1 bright pass, bright.hlsl). Without PTDE_BLOOM the bytecode is unchanged.
// PTDE_CURVE permutation (g_tmColAdjPtdePS / g_tmColAdjPtdeBloomPS, bound while [Tonemap] Curve=2): no tone curve.
// PTDE applied exposure inside every material shader as a plain gain on gamma-space colour with a hard clip
// (ToneMap_FS: saturate(lit_gamma * c135.x / c135.y)); HDR_ColAdj then only added bloom / shafts, the ToneCorrect
// matrix and grain. Here, from DSR's linear scene and DSR's exposure E:
//     g = saturate(pow(E * x / G, 1/2.2))       G = gGain^-1, the vanilla curve's mid-grey gain (Hable W=4: 2.368)
// = PTDE's saturate(lit_gamma * E_ptde) with E_ptde = (E / G)^(1/2.2) under scene parity (lit_lin = lit_gamma^2.2).
// Exposed mid-grey lands where the vanilla curve shows it; everything the vanilla curve shows above ~0.88 clips per
// channel. gPeak = PTDEShoulder (0: the hard clip; > 0: a quadratic soft knee 1 - s .. 1 + s in gamma units),
// gOutScale = PTDEBleach (0: off, PTDE; > 0: NOT PTDE, pulls the other channels toward a channel that is past white).
// Build: py -3 shaders/tonemap/compile.py  ->  shaders/tonemap/generated/g_tmColAdjPS.h (+ g_tmColAdjBloomPS.h,
// g_tmColAdjPtdePS.h, g_tmColAdjPtdeBloomPS.h)

cbuffer Globals : register(b0)
{
    float4 c[72];
};

cbuffer TonemapParams : register(b1)
{
    uint gCurve;       // 0 vanilla, 1 GT7, 2 PTDE (PTDE_CURVE permutation)
    float gGain;       // exposed scene -> GT7 framebuffer units (1.0 = 100 cd/m2); PTDE: 1 / G
    float gPeak;       // curve peak, framebuffer units (SDR: 2.5 = 250 cd/m2); PTDE: PTDEShoulder
    float gOutScale;   // framebuffer units -> display 0..1 (100 / paper white nits); PTDE: PTDEBleach
    float gMidPoint;   // 0.538
    float gToe;        // 1.28
    float gLinearEnd;  // linearSection * peak
    float gBlend;      // UCS-chroma share of the final blend (0.6)
    float gKA;         // shoulder kA + kB * exp(kC * x)
    float gKB;
    float gKC;
    float gPeakUcs;    // ICtCp intensity of (peak, peak, peak)
    float gFadeStart;  // chroma fade, fraction of gPeakUcs (0.98 .. 1.16)
    float gFadeEnd;
    float2 gPad;       // x: PTDE_BLOOM weight scale; y: Saturation - 1
};

Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
Texture2D t3 : register(t3);
Texture2D t5 : register(t5);
SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s3 : register(s3);
SamplerState s5 : register(s5);

// Rec.709 luma exactly as the shipped program encodes it (0.212673 / 0.715152 / 0.072175 round differently).
static const float3 kRec709Luma = float3(asfloat(0x3e59c6edu), asfloat(0x3f371437u), asfloat(0x3d93d07du));

float Exposure()
{
    float a = t5.Sample(s5, float2(0.5, 0.5)).x;
    a = min(max(a, c[56].z), c[56].w);
    return c[54].x / (a + 0.0001);
}

// ---- GT7 (Polyphony Digital, gt7_tone_mapping.cpp v1.0, MIT) ----------------------------------------------------
static const float kPqM1 = 0.1593017578125;
static const float kPqM2 = 78.84375;
static const float kPqC1 = 0.8359375;
static const float kPqC2 = 18.8515625;
static const float kPqC3 = 18.6875;
static const float kPqPeak = 10000.0;   // cd/m2
static const float kRefLum = 100.0;     // cd/m2 per framebuffer unit

// Framebuffer value -> PQ code value.
float3 InvEotfPq(float3 fb)
{
    float3 y = max(fb * (kRefLum / kPqPeak), 0.0);
    float3 ym = pow(y, kPqM1);
    return exp(kPqM2 * (log(kPqC1 + kPqC2 * ym) - log(1.0 + kPqC3 * ym)));
}

// PQ code value -> framebuffer value.
float3 EotfPq(float3 n)
{
    n = saturate(n);
    float3 np = pow(n, 1.0 / kPqM2);
    float3 l = max(np - kPqC1, 0.0) / (kPqC2 - kPqC3 * np);
    return pow(l, 1.0 / kPqM1) * (kPqPeak / kRefLum);
}

float3 RgbToICtCp(float3 rgb) // linear Rec.2020, framebuffer units
{
    float3 lms = float3(dot(rgb, float3(1688.0, 2146.0, 262.0)), dot(rgb, float3(683.0, 2951.0, 462.0)),
                        dot(rgb, float3(99.0, 309.0, 3688.0))) / 4096.0;
    float3 pq = InvEotfPq(lms);
    return float3(dot(pq, float3(2048.0, 2048.0, 0.0)), dot(pq, float3(6610.0, -13613.0, 7003.0)),
                  dot(pq, float3(17933.0, -17390.0, -543.0))) / 4096.0;
}

float3 ICtCpToRgb(float3 i)
{
    float3 pq = float3(i.x + 0.00860904 * i.y + 0.11103 * i.z, i.x - 0.00860904 * i.y - 0.11103 * i.z,
                       i.x + 0.560031 * i.y - 0.320627 * i.z);
    float3 lms = EotfPq(pq);
    return float3(dot(lms, float3(3.43661, -2.50645, 0.0698454)), dot(lms, float3(-0.79133, 1.9836, -0.192271)),
                  dot(lms, float3(-0.0259499, -0.0989137, 1.12486)));
}

float GtCurve(float x)
{
    if (x < 0.0)
        return 0.0;
    if (x >= gLinearEnd)
        return gKA + gKB * exp(x * gKC);
    float wLinear = smoothstep(0.0, gMidPoint, x);
    float toe = gMidPoint * pow(abs(x / gMidPoint), gToe);
    return (1.0 - wLinear) * toe + wLinear * x;
}

float3 Gt7(float3 rgb) // linear Rec.2020 framebuffer units in -> display-linear Rec.2020 (0..peak*outScale) out
{
    float3 ucs = RgbToICtCp(rgb);
    float3 skewed = float3(GtCurve(rgb.r), GtCurve(rgb.g), GtCurve(rgb.b));
    float3 skewedUcs = RgbToICtCp(skewed);
    float chroma = 1.0 - smoothstep(gFadeStart, gFadeEnd, ucs.x / gPeakUcs);
    float3 scaled = ICtCpToRgb(float3(skewedUcs.x, ucs.y * chroma, ucs.z * chroma));
    float3 blended = (1.0 - gBlend) * skewed + gBlend * scaled;
    return gOutScale * min(blended, gPeak);
}

static const float3x3 kRec709To2020 = {
    0.627403914928, 0.329283038378, 0.043313046694,
    0.069097289358, 0.919540395075, 0.011362315566,
    0.016391438875, 0.088013307877, 0.895595253248 };
static const float3x3 kRec2020To709 = {
    1.660491002108, -0.587641138789, -0.072849863319,
    -0.124550474522, 1.132899897126, -0.008349422604,
    -0.018150763354, -0.100578898008, 1.118729661363 };

float4 main(float4 pos : SV_Position, float4 v1 : TEXCOORD1) : SV_Target
{
    // Scene + bloom (near / far weight by t1.a) + light shafts, before exposure.
    float3 scene = max(t0.Sample(s0, v1.xy).xyz, 0.000001);
    float4 bloom = t1.Sample(s1, v1.xy);
    float3 bloomRgb = max(bloom.xyz, 0.000001);
    float bloomA = saturate(bloom.w);
    float3 shaft = t3.Sample(s3, v1.xy).xyz;
#ifdef PTDE_BLOOM
    float bloomW = (bloomA * (c[71].y - c[56].x) + c[56].x) * gPad.x;
#else
    float bloomW = bloomA * (c[71].y - c[56].x) + c[56].x;
    scene = bloomW * bloomRgb + scene;
#endif
    scene = c[56].y * shaft + scene;

#ifdef PTDE_CURVE
    // PTDE: exposure gain in gamma space and a hard per-channel clip; no curve. The max keeps log2 finite even if a
    // shaft texel were negative (min(NaN, x) = x would otherwise turn it white under PTDEShoulder).
    float3 gp = exp2(log2(max((Exposure() * gGain) * scene, 1e-12)) * (1.0 / 2.2));
    [branch] if (gOutScale > 0.0) // PTDEBleach (not PTDE): spill past white into the other channels
    {
        float m = max(gp.x, max(gp.y, gp.z));
        gp = lerp(gp, m, saturate((m - 1.0) * gOutScale));
    }
    [branch] if (gPeak > 0.0) // PTDEShoulder: C1 quadratic knee from 1 - s to 1 + s
    {
        float3 y = min(gp, 1.0 + gPeak); // y = 1 + s maps to exactly 1, slope 0
        float3 k = max(y - (1.0 - gPeak), 0.0);
        gp = y - k * k / (4.0 * gPeak);
    }
    float4 g = float4(saturate(gp), 1.0);
#else
    float3 col;
    [branch] if (gCurve == 0)
    {
        [forcecase] switch ((uint)c[57].x)
        {
        case 0:
        {
            float3 x = Exposure() * scene;
            float cb = c[55].y * c[55].z;
            float2 de_df = c[54].zw * c[55].w;
            float3 num = x * (c[55].x * x + cb) + de_df.x;
            float3 den = x * (c[55].x * x + c[55].y) + de_df.y;
            float ef = c[54].z / c[54].w;
            float3 h = num / den - ef;
            float w = c[54].y;
            float hw = (w * (c[55].x * w + cb) + de_df.x) / (w * (c[55].x * w + c[55].y) + de_df.y) - ef;
            col = h / hw;
            break;
        }
        case 1:
        {
            float3 x = Exposure() * scene;
            float l = max(dot(x, kRec709Luma), 0.0001);
            col = (x * (l / (l + 1.0))) / l;
            break;
        }
        case 2:
        {
            float3 x = Exposure() * scene;
            float l = max(dot(x, kRec709Luma), 0.0001);
            float r = (l * (l / (c[54].y * c[54].y) + 1.0)) / (l + 1.0);
            col = (x * r) / l;
            break;
        }
        default:
            col = float3(1.0, 0.0, 1.0);
            break;
        }
    }
    else
    {
        float3 x = mul(kRec709To2020, (Exposure() * gGain) * scene);
        col = mul(kRec2020To709, Gt7(x));
    }

    // Vanilla post chain: saturate, gamma 2.2, ToneCorrect matrix, grain overlay, alpha = Rec.601 luma.
    col = saturate(col);
    float4 g = float4(exp2(log2(col) * (1.0 / 2.2)), 1.0);
#endif
#ifdef PTDE_BLOOM
    g.xyz = bloomW * bloomRgb + g.xyz; // PTDE: sat(scene) + bloomRate * bloom, unsaturated until the 8-bit target
#endif
    float3 adj = float3(dot(g, c[62]), dot(g, c[63]), dot(g, c[64]));
    // [Tonemap] Saturation: gPad.y = Saturation - 1 (0 = vanilla, skipped so the vanilla path stays exact).
    [branch] if (gPad.y != 0.0)
        adj += gPad.y * (adj - dot(adj, float3(0.2126, 0.7152, 0.0722)));
    float3 n = t2.Sample(s2, v1.zw).xyz;
    float3 multiply = n * adj;
    multiply = multiply + multiply;
    float3 screen = 1.0 - n;
    screen = screen + screen;
    screen = 1.0 - screen * (1.0 - adj);
    bool3 low = 0.5 >= n;
    float3 o = screen * (low ? 1.0 : 0.0) + (low ? 0.0 : 1.0) * multiply;
    o = c[68].x * (o - adj) + adj;
    return float4(o, dot(o, float3(0.299, 0.587, 0.114)));
}
