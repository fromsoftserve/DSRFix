// Shared by the depth-of-field substitutes ("dsrr shader mod/dof-ptde-vs-dsr.md", include/dof_model.h).
//
// Vanilla CoC (FRPG_Fil_Dof far rate inline, FRPG_Fil_Dof_NearRate near rate; identical maths in PTDE's SM3 programs):
//   zr   = c8.x / (d * (c8.x - c8.y) + c8.y)           d = depth texel (0..1, 1 = far plane; standard Z)
//   far  = saturate(saturate((zr - c9.x / c8.y) / (c9.y / c8.y - c9.x / c8.y)) * c9.z)   (+ the screen-edge term)
//   near = saturate((zr - c10.x / c8.y) / (c10.y / c8.y - c10.x / c8.y)) * c10.z
// so zr * c8.y is the distance in the units of c9.xy / c10.xy (DofBank begin / end, metres), c9.z / c10.z the
// strengths. The substitutes keep that order of operations and only replace the begin / end / strength values
// (DofBand below = DofModel::Band in include/dof_model.h).
cbuffer DofParams : register(b1)
{
    float gFarMul;        // Strength * FarStrength
    float gNearMul;       // Strength * NearStrength
    float gFocusScale;    // FocusDistanceScale
    float gFocusOffset;   // FocusDistanceOffset (metres, far begin only)
    float gTransition;    // TransitionScale
    float gMaxBlur;       // MaxBlur (3.4e38 = off)
    float gAutofocus;     // 1 = the focus distance comes from tFocus.x
    float gNearRatio;     // AutofocusNearRatio: near begin <= ratio * focus
    float2 gBlurScale;    // blur passes: tap spread per axis (1 = vanilla)
    float gBlurWiden;     // 1 = widened blur path
    float gPad0;
};

Texture2D<float4> tFocus : register(t7); // autofocus state (x = smoothed focus distance), dof_autofocus.hlsl

float DofFocus()
{
    return tFocus.Load(int3(0, 0, 0)).x;
}

// Far band: begin / end in metres, strength. Identity parameters reproduce the inputs exactly.
void DofFarBand(inout float b, inout float e, inout float m)
{
    float f0 = gAutofocus > 0.5 ? DofFocus() : b;
    float nb = max(f0 * gFocusScale + gFocusOffset, 0.0);
    float ne = e + (nb - b) + (e - b) * (gTransition - 1.0);
    b = nb;
    e = ne;
    m = m * gFarMul;
}

// Near band (begin > end: the blur ramps up toward the camera).
void DofNearBand(inout float b, inout float e, inout float m)
{
    float nb = b * gFocusScale;
    if (gAutofocus > 0.5)
        nb = min(nb, gNearRatio * max(DofFocus() * gFocusScale + gFocusOffset, 0.0));
    float ne = e + (nb - b) + (e - b) * (gTransition - 1.0);
    b = nb;
    e = ne;
    m = m * gNearMul;
}
