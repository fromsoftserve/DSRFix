// rc_harness entry point: runs every registered suite and prints a per-suite summary.
// Exit code 0 = every suite PASSed (TODO stubs excepted; SKIPs of required suites count as failure unless
// --allow-skip). See tools/rc_harness/README.md.
#include "harness.h"

#include <cstdio>
#include <iostream>

namespace rch {

std::vector<Suite>& registry()
{
    static std::vector<Suite> suites;
    return suites;
}

bool Context::check(bool ok, const std::string& what)
{
    if (ok) {
        ++passed;
        if (options.verbose)
            std::cout << "    ok    " << what << "\n";
    } else {
        ++failed;
        std::cout << "    FAIL  " << what << "\n";
    }
    return ok;
}

bool Context::checkMany(uint32_t count, uint32_t failures, const std::string& what, const std::string& firstFailure)
{
    passed += count - std::min(count, failures);
    failed += std::min(count, failures);
    if (failures) {
        std::cout << "    FAIL  " << what << " (" << failures << " of " << count << " failed)\n";
        if (!firstFailure.empty())
            std::cout << "          first: " << firstFailure << "\n";
    } else if (options.verbose) {
        std::cout << "    ok    " << what << " (" << count << " checks)\n";
    }
    return failures == 0;
}

void Context::skip(const std::string& why)
{
    skipped = true;
    reason = why;
}

void Context::todo(const std::string& why)
{
    todoed = true;
    reason = why;
}

void Context::note(const std::string& text) const
{
    std::cout << "    note  " << text << "\n";
}

std::vector<fs::path> shaderDirs(const Options& options)
{
    return { options.rcShaderDir, options.root / "shaders" };
}

fs::path harnessShader(const Options& options, const char* name)
{
    return options.root / "shaders" / name;
}

bool rcFileExists(const Options& options, const char* name)
{
    return fs::exists(options.rcShaderDir / name);
}

std::string hex(uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08x", v);
    return b;
}

} // namespace rch

using namespace rch;

static void usage()
{
    std::cout << "rc_harness [--warp] [--fl11_1 | --fl12_1] [--allow-skip] [--verbose] [--filter <substr>]\n"
                 "           [--root <tools/rc_harness>] [--rc-dir <shaders/rc>] [--list]\n";
}

int main(int argc, char** argv)
{
    Options options;
    options.root = fs::path(RC_HARNESS_DEFAULT_ROOT);
    bool list = false;
    fs::path rcDir;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--warp")
            options.forceWarp = true;
        else if (a == "--fl11_1")
            options.maxFeatureLevel = D3D_FEATURE_LEVEL_11_1;
        else if (a == "--fl12_1")
            options.maxFeatureLevel = D3D_FEATURE_LEVEL_12_1;
        else if (a == "--allow-skip")
            options.allowSkip = true;
        else if (a == "--verbose" || a == "-v")
            options.verbose = true;
        else if (a == "--list")
            list = true;
        else if (a == "--filter" && i + 1 < argc)
            options.filter = argv[++i];
        else if (a == "--root" && i + 1 < argc)
            options.root = argv[++i];
        else if (a == "--rc-dir" && i + 1 < argc)
            rcDir = argv[++i];
        else {
            usage();
            return a == "--help" || a == "-h" ? 0 : 2;
        }
    }
    // tools/rc_harness -> dlaa-native
    const fs::path repo = options.root.parent_path().parent_path();
    options.rcShaderDir = rcDir.empty() ? repo / "shaders" / "rc" : rcDir;
    options.contractDoc = repo / "docs" / "rc-contract.md";

    if (list) {
        for (const auto& s : registry())
            std::cout << s.name << (s.required ? "" : " (optional)") << " - " << s.description << "\n";
        return 0;
    }

    Gpu gpu;
    const bool haveGpu = gpu.init(options);
    std::cout << "rc_harness\n  device:   " << (haveGpu ? gpu.adapterName() : std::string("<none>"))
              << (haveGpu ? " (FL " + featureLevelName(gpu.featureLevel()) + ")" : std::string())
              << "\n  rc dir:   " << options.rcShaderDir.string()
              << (fs::exists(options.rcShaderDir) ? "" : "  [missing]") << "\n  contract: "
              << options.contractDoc.string() << (fs::exists(options.contractDoc) ? "" : "  [missing]") << "\n\n";

    struct Row {
        std::string name;
        Status status;
        uint32_t passed, failed;
        bool required;
        std::string reason;
    };
    std::vector<Row> rows;
    for (const auto& suite : registry()) {
        if (!options.filter.empty() && suite.name.find(options.filter) == std::string::npos)
            continue;
        std::cout << "[" << suite.name << "] " << suite.description << "\n";
        Context ctx(options, haveGpu ? &gpu : nullptr);
        if (suite.needsGpu && !haveGpu)
            ctx.skip("no D3D11 device");
        else {
            try {
                suite.run(ctx);
            } catch (const std::exception& e) {
                ctx.check(false, std::string("exception: ") + e.what());
            }
        }
        Status st = ctx.failed ? Status::Fail : ctx.todoed ? Status::Todo : ctx.skipped ? Status::Skip : Status::Pass;
        if (st == Status::Pass && ctx.passed == 0)
            st = Status::Skip, ctx.reason = ctx.reason.empty() ? "no checks ran" : ctx.reason;
        if (!ctx.reason.empty())
            std::cout << "    " << (st == Status::Todo ? "todo  " : "skip  ") << ctx.reason << "\n";
        rows.push_back({ suite.name, st, ctx.passed, ctx.failed, suite.required, ctx.reason });
    }

    std::cout << "\nSummary\n";
    uint32_t totalPass = 0, totalFail = 0;
    bool ok = true;
    for (const auto& r : rows) {
        const char* label = r.status == Status::Pass ? "PASS" : r.status == Status::Fail ? "FAIL"
            : r.status == Status::Skip                ? "SKIP"
                                                      : "TODO";
        std::printf("  %-4s  %-28s %6u passed %5u failed%s\n", label, r.name.c_str(), r.passed, r.failed,
            r.required ? "" : "  (optional)");
        totalPass += r.passed;
        totalFail += r.failed;
        if (r.status == Status::Fail)
            ok = false;
        if (r.status == Status::Skip && r.required && !options.allowSkip)
            ok = false;
    }
    std::printf("  total: %u checks passed, %u failed -> %s\n", totalPass, totalFail, ok ? "OK" : "NOT OK");
    return ok ? 0 : 1;
}
