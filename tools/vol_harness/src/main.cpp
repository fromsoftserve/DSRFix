// vol_harness: offline validation of the volumetrics passes (docs/vol-contract.md, shaders/vol/).
//   vol_harness.exe [--warp] [--bench] [--suite N[,M]] [--verbose] [--repo <.wt_vol>]
// Exit code 0 when no check failed (pending checks do not fail the run).
#include "common.h"
#include "gpu.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>

namespace
{
std::string Run(const std::string& cmd)
{
    std::string out;
    std::unique_ptr<FILE, decltype(&_pclose)> p(_popen(cmd.c_str(), "r"), &_pclose);
    if (!p)
        return out;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), p.get()))
        out += buf;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
        out.pop_back();
    return out;
}
}

int main(int argc, char** argv)
{
    using namespace vh;
    g_root = VOL_HARNESS_ROOT;
    g_repo = g_root + "/../..";
    std::set<int> only;
    for (int i = 1; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--warp")) g_warp = true;
        else if (!std::strcmp(argv[i], "--bench")) g_bench = true;
        else if (!std::strcmp(argv[i], "--verbose")) g_verbose = true;
        else if (!std::strcmp(argv[i], "--repo") && i + 1 < argc) g_repo = argv[++i];
        else if (!std::strcmp(argv[i], "--suite") && i + 1 < argc)
        {
            for (char* t = std::strtok(argv[++i], ","); t; t = std::strtok(nullptr, ","))
                only.insert(std::atoi(t));
        }
        else
        {
            std::printf("usage: vol_harness [--warp] [--bench] [--suite N[,M]] [--verbose] [--repo dir]\n");
            return 2;
        }
    }
    const std::string git = "git -C \"" + g_repo + "\" ";
    std::printf("vol_harness: repo %s\n  HEAD %s\n", g_repo.c_str(), Run(git + "log -1 --format=\"%h %s\"").c_str());
    const std::string dirty = Run(git + "status --porcelain -- src/vol_probe.cpp include/vol.h include/vol_fog.h shaders/vol src/vol_fog.cpp");
    std::printf("  implementer files dirty: %s\n", dirty.empty() ? "no" : ("\n" + dirty).c_str());
    if (!InitDevice(g_warp))
    {
        std::printf("D3D11 device creation failed\n");
        return 3;
    }
    std::printf("  device %s, FL %x%s\n", AdapterName().c_str(), FeatureLevel(), g_warp ? " (WARP)" : "");

    std::vector<Suite> suites = Suites();
    std::sort(suites.begin(), suites.end(), [](const Suite& a, const Suite& b) { return a.id < b.id; });
    int totalPass = 0, totalFail = 0, totalPending = 0;
    std::string summary;
    for (const Suite& s : suites)
    {
        if (!only.empty() && !only.count(s.id))
            continue;
        if (s.id == 7 && !g_bench)
            continue;
        std::printf("\n== suite %d: %s\n", s.id, s.name);
        SuiteCounters() = {};
        if (!Dev())
            InitDevice(g_warp);
        s.run();
        const Counters c = SuiteCounters();
        std::printf("   suite %d: %d pass, %d fail, %d pending\n", s.id, c.pass, c.fail, c.pending);
        summary += Fmt("  suite %d %-58s %4d pass %3d fail %3d pending\n", s.id, s.name, c.pass, c.fail, c.pending);
        totalPass += c.pass;
        totalFail += c.fail;
        totalPending += c.pending;
    }
    std::printf("\nsummary\n%s  total %d pass, %d fail, %d pending -> %s\n", summary.c_str(), totalPass, totalFail,
        totalPending, totalFail ? "FAIL" : "PASS");
    ShutdownDevice();
    return totalFail ? 1 : 0;
}
