#pragma once
// LVF-AO v1 CPU side that is shared with tools/lvf_test: constant buffer layouts (shaders/rc/lvf_ao.hlsl) and the camera
// maths (docs/lvf-ao-port.md "The camera problem"). Header only, no D3D, no dependencies.
#include <cmath>
#include <cstdint>
#include <cstring>

namespace lvf
{
inline constexpr uint32_t kMaxLevels = 4;

// cbuffer LvfCamera (b1). Written ONLY on the immediate context.
struct CameraCb
{
    float basisX[4];       // xyz: view +x in eye-relative world; w: camera valid
    float basisY[4];       // xyz: view +y; w: previous camera valid
    float basisZ[4];       // xyz: view +z (forward)
    float prevW2C[4][4];   // previous world -> clip, rows (clip = P.x * r0 + P.y * r1 + P.z * r2 + r3), P = eye-relative to the previous eye
    float eyeDelta[4];     // xyz: eye - previous eye; w: voxel grid valid
    float eyeLocal[4][4];  // per level: xyz eye in voxel units minus origin, w voxel size (m)
    int32_t origin[4][4];  // per level: xyz absolute voxel coordinate of the corner
    float grid[4];         // x: level count
};
static_assert(sizeof(CameraCb) == 272, "LvfCamera layout");

// cbuffer LvfParams (b2). Written on the recording (deferred) context, per dispatch group.
struct ParamsCb
{
    float range[4];     // far radius (m), near radius t0 (m), cone ratio, self skip (voxels)
    float temporal[4];  // normal offset (voxels), temporal blend, half-res width, half-res height
    uint32_t rays[4];   // rays per pixel, frame, flags (bit 0: history valid), max DDA steps
    float split[4];     // x: lodOverlap, y: lvfOwnsSplit (1 = LVF feeds RC t27 so split at effNearR; 0 = RC V/V0 split at t0), z/w: 0
};
static_assert(sizeof(ParamsCb) == 64, "ParamsCb must match LvfParams");

// The voxel clipmap state of the last RC frame (rcv::CurrentClipmap).
struct Clipmap
{
    bool valid = false;
    int32_t origin[kMaxLevels][3] = {};
    float voxelSize = 0.25f; // level 0, level l = voxelSize * 2^l
    uint32_t levels = 0;
};

// One frame's camera from the TAA capture's constants: clipToWorld (row-vector convention, double) and the absolute eye.
struct CameraState
{
    bool valid = false;
    double clipToWorld[16] = {}; // [row * 4 + col]; eye-relative world = H(clip * M)
    double eye[3] = {};
};

// `stored` = the 64 bytes at TAA constant offset 928 (the transposed clipToWorld, core.cpp BuildConstants), `eye` = the
// 12 bytes at offset 1248.
inline CameraState MakeCameraState(const float stored[16], const float eye[3])
{
    CameraState s;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
        {
            const double v = stored[c * 4 + r];
            if (!std::isfinite(v))
                return s;
            s.clipToWorld[r * 4 + c] = v;
        }
    for (int i = 0; i < 3; ++i)
    {
        if (!std::isfinite(eye[i]))
            return s;
        s.eye[i] = eye[i];
    }
    s.valid = true;
    return s;
}

// Eye-relative world position of a clip-space point (ndc x, y, depth, w = 1). False when the homogeneous w is ~0.
inline bool UnprojectRel(const CameraState& s, double x, double y, double z, double out[3])
{
    const double c[4] = { x, y, z, 1.0 };
    double h[4] = {};
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i)
            h[j] += c[i] * s.clipToWorld[i * 4 + j];
    if (!(std::fabs(h[3]) > 1e-30))
        return false;
    for (int j = 0; j < 3; ++j)
        out[j] = h[j] / h[3];
    return true;
}

namespace detail
{
inline bool Invert4(const double m[16], double out[16])
{
    double a[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
        {
            a[r][c] = m[r * 4 + c];
            a[r][c + 4] = r == c ? 1.0 : 0.0;
        }
    for (int col = 0; col < 4; ++col)
    {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r)
            if (std::fabs(a[r][col]) > std::fabs(a[pivot][col]))
                pivot = r;
        if (!(std::fabs(a[pivot][col]) > 1e-300))
            return false;
        if (pivot != col)
            for (int c = 0; c < 8; ++c)
            {
                const double t = a[col][c];
                a[col][c] = a[pivot][c];
                a[pivot][c] = t;
            }
        const double inv = 1.0 / a[col][col];
        for (int c = 0; c < 8; ++c)
            a[col][c] *= inv;
        for (int r = 0; r < 4; ++r)
            if (r != col)
            {
                const double f = a[r][col];
                for (int c = 0; c < 8; ++c)
                    a[r][c] -= f * a[col][c];
            }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = a[r][c + 4];
    return true;
}

inline void Normalize(double v[3])
{
    const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 0.0)
        for (int i = 0; i < 3; ++i)
            v[i] /= l;
}
} // namespace detail

// Fills `out` completely (zero = camera invalid, far field off). `prev` null or invalid: no history this frame. `grid` invalid:
// no voxels (the far field returns 1). A jump of the eye of more than `cutDistance` m counts as a camera cut (no history).
inline void BuildCameraCb(const CameraState& cur, const CameraState* prev, const Clipmap& grid, double cutDistance,
    CameraCb& out)
{
    std::memset(&out, 0, sizeof(out));
    if (!cur.valid)
        return;
    // View basis: moving clip x / y at a fixed ndc depth moves the point along the view x / y axes at a fixed view z.
    double p0[3], px[3], py[3];
    if (!UnprojectRel(cur, 0.0, 0.0, 0.5, p0) || !UnprojectRel(cur, 0.1, 0.0, 0.5, px) ||
        !UnprojectRel(cur, 0.0, 0.1, 0.5, py))
        return;
    double ex[3], ey[3], ez[3];
    for (int i = 0; i < 3; ++i)
    {
        ex[i] = px[i] - p0[i];
        ey[i] = py[i] - p0[i];
    }
    detail::Normalize(ex);
    detail::Normalize(ey);
    // ez from the axis ray, re-orthogonalised against ex / ey (a jittered capture has a sub-pixel ray offset).
    ez[0] = ex[1] * ey[2] - ex[2] * ey[1];
    ez[1] = ex[2] * ey[0] - ex[0] * ey[2];
    ez[2] = ex[0] * ey[1] - ex[1] * ey[0];
    if (ez[0] * p0[0] + ez[1] * p0[1] + ez[2] * p0[2] < 0.0)
        for (double& v : ez)
            v = -v;
    detail::Normalize(ez);
    for (int i = 0; i < 3; ++i)
    {
        out.basisX[i] = float(ex[i]);
        out.basisY[i] = float(ey[i]);
        out.basisZ[i] = float(ez[i]);
    }
    out.basisX[3] = 1.0f;

    if (prev && prev->valid)
    {
        double d[3];
        for (int i = 0; i < 3; ++i)
            d[i] = cur.eye[i] - prev->eye[i];
        double w2c[16];
        if (std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) <= cutDistance && detail::Invert4(prev->clipToWorld, w2c))
        {
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    out.prevW2C[r][c] = float(w2c[r * 4 + c]);
            for (int i = 0; i < 3; ++i)
                out.eyeDelta[i] = float(d[i]);
            out.basisY[3] = 1.0f;
        }
    }
    if (grid.valid && grid.levels > 0)
    {
        const uint32_t levels = grid.levels < kMaxLevels ? grid.levels : kMaxLevels;
        for (uint32_t l = 0; l < levels; ++l)
        {
            const double size = double(grid.voxelSize) * double(1u << l);
            for (int i = 0; i < 3; ++i)
            {
                out.eyeLocal[l][i] = float(cur.eye[i] / size - double(grid.origin[l][i]));
                out.origin[l][i] = grid.origin[l][i];
            }
            out.eyeLocal[l][3] = float(size);
        }
        out.grid[0] = float(levels);
        out.eyeDelta[3] = 1.0f;
    }
}
} // namespace lvf
