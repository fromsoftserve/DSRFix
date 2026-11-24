// DSR layout contract mirror (docs/rc-contract.md v1): constants, keys, cells, LOD, parents, slots.
// Written from the contract text and PTDE (not from shaders/rc), so the parity suite is an independent check.
// PTDE-generic bin / interval / R11G11B10 math lives in rc_mirror.h.
#pragma once

#include "harness.h"
#include "rc_mirror.h"

#include <array>
#include <climits>
#include <cmath>

namespace rch::contract {

// --- §2 constants ---
inline constexpr uint32_t Cascades = 4;
inline constexpr std::array<uint32_t, 4> Capacities = { 49152, 16384, 5120, 1536 };
inline constexpr std::array<uint32_t, 5> DataBases = { 0, 49152, 65536, 70656, 72192 };
inline constexpr uint32_t TotalCapacity = 72192;
inline constexpr uint32_t TableProbes = 32;
inline constexpr float BaseCell = 1.0f / 64.0f;
inline constexpr int32_t MaxLevel = 20;
inline constexpr uint32_t NoProbe = 0xffffffffu;
inline constexpr uint32_t Pending = 0xfffffffeu;
inline constexpr uint32_t NoReduced = 0xffffffffu;
inline constexpr uint32_t RecordStride = 2;
inline constexpr uint32_t Lifetime = 32;
inline constexpr uint32_t PressureFrames = 4;
inline constexpr uint32_t ProbeStride = 32; // §5 RcProbes row

inline constexpr uint32_t capacity(uint32_t n) { return Capacities[n]; }
inline constexpr uint32_t dataBase(uint32_t n) { return DataBases[n]; }
inline constexpr uint32_t tableSlots(uint32_t n) { return 2 * capacity(n); }
inline constexpr uint32_t tableBase(uint32_t n) { return 2 * dataBase(n); }
inline constexpr uint32_t cascadeOf(uint32_t index)
{
    uint32_t n = 0;
    while (n + 1 < Cascades && index >= dataBase(n + 1))
        ++n;
    return n;
}

// --- §3 keys and parents ---
inline std::array<uint32_t, 2> key(int32_t x, int32_t y, int32_t z, int32_t level, uint32_t n)
{
    return mirror::ptde::key(x, y, z, level, n);
}
inline constexpr int32_t parentCell(int32_t c) { return c >> 1; }
// int32 arithmetic as on the GPU: (c - 1) wraps at INT32_MIN (unreachable: cells stay far inside the int range).
inline constexpr int32_t mergeParentBase(int32_t c) { return int32_t(uint32_t(c) - 1u) >> 1; }
// Contract formula: per axis 0.75 when o == (~c & 1), else 0.25.
inline float mergeParentWeight(const std::array<int32_t, 3>& c, const std::array<int32_t, 3>& o)
{
    float w = 1.0f;
    for (int i = 0; i < 3; ++i)
        w *= o[i] == (~c[i] & 1) ? 0.75f : 0.25f;
    return w;
}

// --- §5 slots ---
inline constexpr uint32_t binSlot(uint32_t n, uint32_t index, uint32_t bin)
{
    return (index - dataBase(n)) * mirror::binCount(n) + bin;
}
inline constexpr uint32_t reducedBase(uint32_t n)
{
    uint32_t b = 0;
    for (uint32_t k = 1; k < n; ++k)
        b += capacity(k) * mirror::binCount(k) / 4;
    return b;
}
inline constexpr uint32_t reducedSlot(uint32_t n, uint32_t index, uint32_t j)
{
    return reducedBase(n) + (index - dataBase(n)) * mirror::binCount(n - 1) + j;
}

// --- §4 intervals and LOD (float math in the order the shader is specified) ---
inline float cellSize(int32_t level) { return BaseCell * std::ldexp(1.0f, level); }
inline float intervalEnd(uint32_t n, float c0Cell) { return mirror::C0Length * c0Cell * std::ldexp(1.0f, int(2 * n)); }
inline int32_t levelForCell(float wanted)
{
    const float l = std::floor(std::log2(wanted / BaseCell));
    if (!(l > -1e9f)) // -inf, NaN
        return 0;
    return std::clamp(int32_t(std::min(l, 1e9f)), 0, MaxLevel - 1);
}

// --- §1 absolute cells ---
using Int3 = std::array<int32_t, 3>;
using Float3 = std::array<float, 3>;
// Base-cell coordinate u = (rel + camFrac) / RcBaseCell, as float (the shader's only rounding).
inline float baseUnits(float rel, float camFrac) { return (rel + camFrac) / BaseCell; }
inline Int3 baseCell(const Float3& rel, const Int3& camCell, const Float3& camFrac)
{
    Int3 c{};
    for (int i = 0; i < 3; ++i)
        c[i] = camCell[i] + int32_t(std::floor(baseUnits(rel[i], camFrac[i])));
    return c;
}
inline Int3 absCell(const Float3& rel, const Int3& camCell, const Float3& camFrac, int32_t level)
{
    Int3 c = baseCell(rel, camCell, camFrac);
    for (auto& v : c)
        v >>= level;
    return c;
}
// Exact (double) reference of the cell coordinate: base = floor(abs / size - offset), frac in [0, 1).
inline void cellCoordExact(const Float3& rel, const Int3& camCell, const Float3& camFrac, int32_t level, float offset,
    Int3& base, std::array<double, 3>& frac)
{
    const double scale = std::ldexp(1.0, level);
    for (int i = 0; i < 3; ++i) {
        const double u = (double(camCell[i]) + double(baseUnits(rel[i], camFrac[i]))) / scale - double(offset);
        const double f = std::floor(u);
        base[i] = int32_t(f);
        frac[i] = u - f;
    }
}

inline float viewZ(float depth, float m22, float m32) { return m32 / (depth - m22); }
inline std::array<uint32_t, 2> recordsExtent(uint32_t w, uint32_t h)
{
    return { (w + RecordStride - 1) / RecordStride, (h + RecordStride - 1) / RecordStride };
}
inline std::array<uint32_t, 2> recordSource(uint32_t qx, uint32_t qy, uint32_t w, uint32_t h)
{
    return { std::min(qx * RecordStride, w - 1), std::min(qy * RecordStride, h - 1) };
}

// --- Parity section 7 (shaders/rc_parity_keys.hlsl) ---
inline constexpr bool HaveKeyContract = true;
inline constexpr uint32_t KeyStride = 16;
inline constexpr uint32_t KeyCellVectors = 2048, KeyAbsVectors = 2048, KeyScalarVectors = 1024;
inline constexpr uint32_t KeyParityWords = KeyStride * (KeyCellVectors + KeyAbsVectors + KeyScalarVectors);
enum KeyKind : uint32_t { KindCell = 1, KindAbs = 2, KindScalar = 3 };

void fillKeyParityInput(uint32_t* in);
void checkKeyParity(Context& ctx, const uint32_t* in, const uint32_t* gpu);
void checkContractCpu(Context& ctx); // CPU-only geometric checks of the contract formulas


} // namespace rch::contract
