// C++ mirror of the Split RC shared math. Ported from the PTDE reference (ptde-split-rc branch:
// src/d3d9/ptde/ptde_rc.h, d3d9_ptde_rc_common.glsl), which is the validated ground truth (11,529 checks).
// The DSR HLSL (shaders/rc/rc_common.hlsl) is compared against these functions; layout-specific values
// (capacities, key packing) come from docs/rc-contract.md and live in rc_contract.h.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace rch::mirror {

inline constexpr uint32_t Cascades = 4;
inline constexpr uint32_t BaseDirections = 4;        // cascade 0: (8, 4) grid, 32 bins
inline constexpr float C0Length = 1.5957691216f;     // interval 0 length in c0 cells, sqrt(32 / 4pi)
inline constexpr float TwoPi = 6.28318530718f;

inline constexpr uint32_t hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// --- Direction bins: equal-area cylindrical (phi, z) grid, Morton indices; children of bin i are 4i..4i+3. ---
inline constexpr uint32_t binGridX(uint32_t n) { return 2 * (BaseDirections << n); }
inline constexpr uint32_t binGridY(uint32_t n) { return BaseDirections << n; }
inline constexpr uint32_t binCount(uint32_t n) { return binGridX(n) * binGridY(n); }

inline constexpr uint32_t spread(uint32_t v)
{
    v &= 0x0000ffffu;
    v = (v | (v << 8)) & 0x00ff00ffu;
    v = (v | (v << 4)) & 0x0f0f0f0fu;
    v = (v | (v << 2)) & 0x33333333u;
    v = (v | (v << 1)) & 0x55555555u;
    return v;
}
inline constexpr uint32_t compact(uint32_t v)
{
    v &= 0x55555555u;
    v = (v | (v >> 1)) & 0x33333333u;
    v = (v | (v >> 2)) & 0x0f0f0f0fu;
    v = (v | (v >> 4)) & 0x00ff00ffu;
    v = (v | (v >> 8)) & 0x0000ffffu;
    return v;
}
inline constexpr uint32_t morton(uint32_t x, uint32_t y) { return spread(x) | (spread(y) << 1); }
inline constexpr std::array<uint32_t, 2> demorton(uint32_t i) { return { compact(i), compact(i >> 1) }; }

using Vec3 = std::array<float, 3>;

inline Vec3 binDirection(uint32_t bin, uint32_t n)
{
    const auto cell = demorton(bin);
    const float u = (float(cell[0]) + 0.5f) / float(binGridX(n));
    const float v = (float(cell[1]) + 0.5f) / float(binGridY(n));
    const float phi = TwoPi * u, z = 2.0f * v - 1.0f;
    const float r = std::sqrt(std::max(1.0f - z * z, 0.0f));
    return { r * std::cos(phi), r * std::sin(phi), z };
}
inline uint32_t directionBin(const Vec3& d, uint32_t n)
{
    float u = std::atan2(d[1], d[0]) / TwoPi;
    u -= std::floor(u);
    const float v = std::clamp(0.5f * d[2] + 0.5f, 0.0f, 1.0f);
    const uint32_t x = std::min(uint32_t(u * float(binGridX(n))), binGridX(n) - 1);
    const uint32_t y = std::min(uint32_t(v * float(binGridY(n))), binGridY(n) - 1);
    return morton(x, y);
}

// Interval (cascade) a hit at distance t falls in: interval n ends at C0Length * c0Cell * 4^n.
inline uint32_t hitCascade(float t, float c0Cell)
{
    const float k = std::ceil(std::max(0.5f * std::log2(t / (C0Length * c0Cell)), 0.0f));
    return uint32_t(std::min(k, float(Cascades - 1)));
}

// --- Probe cells: parent of a cascade n cell is the arithmetic shift >> 1 (floor division, negatives included). ---
inline constexpr int32_t parentCoord(int32_t c) { return c >> 1; } // MSVC/C++20: arithmetic shift for signed
inline constexpr int32_t floorDiv2(int32_t c) { return int32_t(c >= 0 ? c / 2 : -((-int64_t(c) + 1) / 2)); }

// --- R11G11B10 (merged radiance) via truncated half precision. ---
inline uint32_t floatToHalfBits(float v)
{
    if (!(v > 0.0f))
        return 0;
    uint32_t bits = 0;
    std::memcpy(&bits, &v, 4);
    const int32_t e = int32_t(bits >> 23) - 127;
    if (e < -14)
        return uint32_t(std::nearbyint(v * 16777216.0f));
    const uint32_t mant = bits & 0x7fffffu;
    uint32_t half = (uint32_t(e + 15) << 10) | (mant >> 13);
    const uint32_t rest = mant & 0x1fffu;
    if (rest > 0x1000u || (rest == 0x1000u && (half & 1u)))
        half++;
    return std::min(half, 0x7bffu);
}
inline float halfBitsToFloat(uint32_t h)
{
    const uint32_t e = (h >> 10) & 0x1fu, m = h & 0x3ffu;
    if (e == 0)
        return std::ldexp(float(m), -24);
    return std::ldexp(float(m | 0x400u), int(e) - 25);
}
inline uint32_t packR11G11B10(const Vec3& v)
{
    const auto half = [](float x) { return floatToHalfBits(std::clamp(x, 0.0f, 65000.0f)); };
    return ((half(v[0]) >> 4) & 0x7ffu) | (((half(v[1]) >> 4) & 0x7ffu) << 11) | (((half(v[2]) >> 5) & 0x3ffu) << 22);
}
inline Vec3 unpackR11G11B10(uint32_t p)
{
    return { halfBitsToFloat((p & 0x7ffu) << 4), halfBitsToFloat(((p >> 11) & 0x7ffu) << 4),
        halfBitsToFloat(((p >> 22) & 0x3ffu) << 5) };
}

// --- PTDE's per-cascade storage layout (reference values; DSR's come from the contract, see rc_contract.h). ---
namespace ptde {
inline constexpr std::array<uint32_t, 4> Capacities = { 49152, 16384, 5120, 1536 };
inline constexpr uint32_t dataBase(uint32_t n)
{
    uint32_t b = 0;
    for (uint32_t k = 0; k < n; ++k)
        b += Capacities[k];
    return b;
}
inline constexpr uint32_t binBase(uint32_t n)
{
    uint32_t b = 0;
    for (uint32_t k = 0; k < n; ++k)
        b += Capacities[k] * binCount(k);
    return b;
}
// PTDE's start-slot hash and non-zero check word of probe cell c at LOD `level` in cascade n.
inline std::array<uint32_t, 2> key(int32_t x, int32_t y, int32_t z, int32_t level, uint32_t n)
{
    const uint32_t h = hash(uint32_t(x) ^ hash(uint32_t(y) ^ hash(uint32_t(z) ^ hash(uint32_t(level) * 4u + n))));
    return { h, std::max(hash(h ^ 0x9e3779b9u), 1u) };
}
} // namespace ptde

} // namespace rch::mirror
