#include "common.h"

#include <cstdarg>

namespace vh
{
bool g_verbose = false;
std::string g_root, g_repo;
bool g_warp = false, g_bench = false;

namespace
{
Counters g_counters;
int g_failPrints = 0;
}
Counters& SuiteCounters() { return g_counters; }

std::vector<Suite>& Suites()
{
    static std::vector<Suite> s;
    return s;
}

std::string Fmt(const char* f, ...)
{
    char buf[2048];
    va_list a;
    va_start(a, f);
    std::vsnprintf(buf, sizeof(buf), f, a);
    va_end(a);
    return buf;
}

bool Check(bool ok, const char* what, const std::string& detail)
{
    if (ok)
    {
        ++g_counters.pass;
        if (g_verbose)
            std::printf("    ok   %s %s\n", what, detail.c_str());
    }
    else
    {
        ++g_counters.fail;
        if (g_failPrints++ < 400)
            std::printf("    FAIL %s %s\n", what, detail.c_str());
    }
    return ok;
}

bool CheckNear(double got, double expected, double tol, const char* what, const std::string& ctx)
{
    const bool ok = std::isfinite(got) && std::fabs(got - expected) <= tol;
    return Check(ok, what, Fmt("%s got %.9g expected %.9g tol %.3g", ctx.c_str(), got, expected, tol));
}

void Pending(const char* what, const std::string& why)
{
    ++g_counters.pending;
    std::printf("    PEND %s (%s)\n", what, why.c_str());
}

void Info(const std::string& text) { std::printf("    info %s\n", text.c_str()); }

M4 FromRows(const Row* rows)
{
    M4 m;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            m.m[r][c] = rows[r][c];
    return m;
}

bool Inverse(const M4& a, M4& out)
{
    double t[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 8; ++c)
            t[r][c] = c < 4 ? a.m[r][c] : (c - 4 == r ? 1.0 : 0.0);
    for (int col = 0; col < 4; ++col)
    {
        int piv = col;
        for (int r = col + 1; r < 4; ++r)
            if (std::fabs(t[r][col]) > std::fabs(t[piv][col]))
                piv = r;
        if (std::fabs(t[piv][col]) < 1e-30)
            return false;
        if (piv != col)
            for (int c = 0; c < 8; ++c)
                std::swap(t[piv][c], t[col][c]);
        const double inv = 1.0 / t[col][col];
        for (int c = 0; c < 8; ++c)
            t[col][c] *= inv;
        for (int r = 0; r < 4; ++r)
            if (r != col)
            {
                const double f = t[r][col];
                for (int c = 0; c < 8; ++c)
                    t[r][c] -= f * t[col][c];
            }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out.m[r][c] = t[r][c + 4];
    return true;
}

std::array<double, 4> Mul(const M4& a, const std::array<double, 4>& v)
{
    std::array<double, 4> o{};
    for (int r = 0; r < 4; ++r)
        o[r] = a.m[r][0] * v[0] + a.m[r][1] * v[1] + a.m[r][2] * v[2] + a.m[r][3] * v[3];
    return o;
}
}
