// vol_harness: CPU mirror of the game's cascaded receiver lookup, written from docs/vol-contract.md §4.2 (not
// transliterated from any HLSL), plus a synthetic occluder scene with an analytic ground truth.
#pragma once

#include "common.h"

#include <vector>

namespace vh
{
// ---------------------------------------------------------------------------- cascade lookup (§4.2)
struct Lookup
{
    double viewZ = 0;
    int slice = -1;          // dot(StartDist < viewZ, 1) - 1
    double px = 0, py = 0, pz = 0, pw = 1; // position_in_light before the clamp push
    bool inRect = false;     // inside Clamp[slice] (no push happened)
    double u = 0, v = 0, z = 0; // after the push, / w
};
Lookup CascadeLookup(const Fixture& f, V3 p);

// The eye in receiver space: inverse(view-clip) applied to clip (0,0,1,0), divided by w.
V3 Eye(const Fixture& f);
// Receiver-space point for NDC (x, y) at view depth viewZ (= dot(vc w row, p)).
V3 PointAtViewZ(const Fixture& f, double ndcX, double ndcY, double viewZ);
// Clip-space depth z/w of a receiver-space point (what the depth buffer holds).
double ClipDepth(const Fixture& f, V3 p);
V3 Unproject(const Fixture& f, double ndcX, double ndcY, double depth);

// Direction along which atlas (u, v) is constant: normalize(cross(X.xyz, Y.xyz)) of a cascade.
V3 UvNullDir(const Cascade& c);

// ---------------------------------------------------------------------------- synthetic atlas
// Occluders: a checkerboard of square plates on the horizontal plane y = plateY (receiver space), cell size `cell`,
// filled where (floor(x/cell) + floor(z/cell)) is even, inside |x|,|z| < extent. Receivers lie below it.
struct Scene
{
    double plateY = 4.0;
    double cell = 3.0;
    double extent = 400.0;
    double groundY = -1.8;
    bool Filled(double x, double z) const;
    // Analytic sun visibility of a receiver point p (1 = lit, 0 = in a plate's shadow) for light travel dir d.
    double Visibility(V3 p, V3 d) const;
    // Distance (m) from the point where p's light ray crosses the plate plane to the nearest cell edge.
    double EdgeDistance(V3 p, V3 d) const;
};

struct Atlas
{
    int size = 4096;
    std::vector<uint32_t> texels; // R24G8: depth in the low 24 bits (UNORM), stencil 0
    double Depth(int x, int y) const;
};
// Fills each quadrant with its cascade's view of the scene (the caster pass, done analytically): for every texel,
// the line of constant (u, v) is intersected with the plate plane; a filled cell stores z/w there, else 1.0.
void BuildAtlas(const Fixture& f, const Scene& s, Atlas& a, int size = 4096);

// D3D11 SampleCmpLevelZero with the game's s7 (COMPARISON_MIN_MAG_LINEAR_MIP_POINT, BORDER 0, GREATER): returns the
// bilinear-weighted fraction of the 4 taps where ref > texel. Off-texture taps read the border (0).
double SampleCmp(const Atlas& a, double u, double v, double ref, int offX, int offY);
// §4.2 pcf = min(sum of the 3x3 taps / 9, 1). 1 = shadowed. Returns -1 for slice < 0.
double Pcf(const Fixture& f, const Atlas& a, V3 p, Lookup* out = nullptr);
}
