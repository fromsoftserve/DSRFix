// vol_harness: shared check counters, small maths, suite registry.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace vh
{
// ------------------------------------------------------------------------------------------------ checks
struct Counters
{
    int pass = 0, fail = 0, pending = 0;
};
Counters& SuiteCounters();          // counters of the running suite
extern bool g_verbose;

// Records a check. Failures always print; passes print with --verbose.
bool Check(bool ok, const char* what, const std::string& detail = {});
bool CheckNear(double got, double expected, double tol, const char* what, const std::string& ctx = {});
// A check that cannot run yet (the implementer's pass is not there). Never counted as a pass.
void Pending(const char* what, const std::string& why);
void Info(const std::string& text);
std::string Fmt(const char* f, ...);

struct Suite
{
    int id;
    const char* name;
    void (*run)();
};
std::vector<Suite>& Suites();
struct Register
{
    Register(int id, const char* name, void (*run)()) { Suites().push_back({ id, name, run }); }
};

// ------------------------------------------------------------------------------------------------ maths
struct V3
{
    double x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 operator*(V3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
inline double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline double Len(V3 a) { return std::sqrt(Dot(a, a)); }
inline V3 Norm(V3 a) { double l = Len(a); return l > 0 ? a * (1.0 / l) : a; }
inline double AngleDeg(V3 a, V3 b)
{
    double c = Dot(Norm(a), Norm(b));
    c = c > 1 ? 1 : (c < -1 ? -1 : c);
    return std::acos(c) * 57.29577951308232;
}

using Row = std::array<float, 4>;
inline double DotRow(const Row& r, V3 p) { return r[0] * p.x + r[1] * p.y + r[2] * p.z + r[3]; }
inline V3 Xyz(const Row& r) { return { r[0], r[1], r[2] }; }

struct M4
{
    double m[4][4]{};
};
M4 FromRows(const Row* rows);
bool Inverse(const M4& a, M4& out);
std::array<double, 4> Mul(const M4& a, const std::array<double, 4>& v);

// ------------------------------------------------------------------------------------------------ fixtures
struct Cascade
{
    Row x, y, z, w, clamp;
};
struct Fixture
{
    const char* name;
    const char* where;
    Row dir, splits, param, color;
    Cascade c[4];
    Row vc[4];   // PS view-clip rows (receiver space -> clip)
    Row vsVc[4]; // VS view-clip rows
    float vsCam[3];
};
const std::vector<Fixture>& Fixtures();
const Fixture* FindFixture(const char* name);

// Paths (set by main).
extern std::string g_root;   // tools/vol_harness
extern std::string g_repo;   // .wt_vol
extern bool g_warp, g_bench;
}
