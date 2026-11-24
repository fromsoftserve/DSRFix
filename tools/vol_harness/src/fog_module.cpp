// The implementer's C++ fog module (src/vol_fog.cpp, compiled into the harness when present) driven end to end
// through vol::fog::Evaluate: ini keys, sun on/off rules, sun direction, colour passthrough, resize, robustness.
#include "fog_module.h"
#include "fog_rig.h"
#include "mirror.h"
#include "shadow_fixture.h"

#include <algorithm>
#include <fstream>

#ifdef VOL_HAVE_FOG_CPP
#include "vol_fog.h"
#endif

namespace vh
{
#ifdef VOL_HAVE_FOG_CPP
namespace
{
std::vector<std::string> g_log;
void LogSink(const std::string& s)
{
    g_log.push_back(s);
    if (g_verbose)
        std::printf("      [module] %s\n", s.c_str());
}

std::string IniPath() { return g_root + "/build/vol_harness_test.ini"; }

void WriteIni(const std::vector<std::pair<std::string, std::string>>& keys)
{
    std::ofstream f(IniPath(), std::ios::trunc);
    f << "[Vol]\n";
    for (const auto& k : keys)
        f << k.first << "=" << k.second << "\n";
    f.close();
    vol::fog::LoadSettings(std::filesystem::path(IniPath()));
}
}

ModuleFrame::ModuleFrame(const Fixture& fx, UINT width, UINT height) : f(&fx), w(width), h(height)
{
    rig.Build(fx, w, h);
    std::vector<uint32_t> d24(rig.depth.size());
    for (size_t i = 0; i < d24.size(); ++i)
        d24[i] = static_cast<uint32_t>(std::lround(std::clamp(static_cast<double>(rig.depth[i]), 0.0, 1.0) * 16777215.0));
    depth = MakeTex2D(w, h, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_UNKNOWN, d24.data(), w * 4);
    cmp = GameShadowSampler();
    // TAA camera: clipToWorld (row-vector layout) = transpose of inverse(view-clip rows)
    M4 inv;
    Inverse(FromRows(fx.vc), inv);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            clipToWorld[i * 4 + j] = static_cast<float>(inv.m[j][i]);
    eyeAbs[0] = 100.0f;
    eyeAbs[1] = 50.0f;
    eyeAbs[2] = -20.0f;
}

void ModuleFrame::ResetColour(const std::vector<uint32_t>& r11g11b10)
{
    colour = MakeTex2D(w, h, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT,
        r11g11b10.data(), w * 4);
}

std::vector<uint32_t> ModuleFrame::Run(bool lightValid, const float* dirOverride, const float* shadowColorOverride, int mode,
    bool bindAtlas, bool jump)
{
    // A camera jump (> JumpMeters) makes the module snap its smoothed sun factor / colours and drop the history, so
    // every call is a deterministic first frame (the 0.25 s sun ramp would otherwise carry over between cases).
    // The jump is only seen when the previous frame is < 0.25 s old (a longer gap clears the module's havePrev and
    // with it the jump test), so a jump run first primes the module with one frame at the old eye into a scratch
    // target; building a ModuleFrame (analytic atlas) takes longer than that.
    static float s_x = 0.0f;
    if (jump)
    {
        Tex2D scratch = MakeTex2D(w, h, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT,
            nullptr, 0);
        std::swap(scratch, colour);
        Run(lightValid, dirOverride, shadowColorOverride, mode, bindAtlas, false);
        std::swap(scratch, colour);
        s_x += 1000.0f;
    }
    eyeAbs[0] = 100.0f + s_x + extraX;
    vol::fog::Light L;
    L.valid = lightValid;
    const float* dir = dirOverride ? dirOverride : f->dir.data();
    std::copy(dir, dir + 3, L.dir);
    for (int k = 0; k < 4; ++k)
    {
        std::copy(f->c[k].x.begin(), f->c[k].x.end(), L.mtx[k * 4 + 0]);
        std::copy(f->c[k].y.begin(), f->c[k].y.end(), L.mtx[k * 4 + 1]);
        std::copy(f->c[k].z.begin(), f->c[k].z.end(), L.mtx[k * 4 + 2]);
        std::copy(f->c[k].w.begin(), f->c[k].w.end(), L.mtx[k * 4 + 3]);
        std::copy(f->c[k].clamp.begin(), f->c[k].clamp.end(), L.clamp[k]);
    }
    std::copy(f->splits.begin(), f->splits.end(), L.splits);
    std::copy(f->param.begin(), f->param.end(), L.param);
    const float* sc = shadowColorOverride ? shadowColorOverride : f->color.data();
    std::copy(sc, sc + 4, L.shadowColor);
    const float fog[4] = { 0.074f, 0.074f, 0.045f, 0.5f }, ls[4] = { 1.33f, 2.47f, 3.0f, 0.5f };
    std::copy(fog, fog + 4, L.fogCol);
    std::copy(ls, ls + 4, L.lsSun);
    L.hasFogCol = L.hasLsSun = true;
    L.exposure = 1.0f;
    L.hasExposure = true;
    L.frameCascaded = frameCascaded;
    L.frameShadowRgbMax = frameRgbMax;
    L.frameShadowWFrac = frameWFrac;
    L.atlas = bindAtlas ? rig.atlasTex.srv.Get() : nullptr;
    L.cmp = bindAtlas ? cmp.Get() : nullptr;
    vol::fog::View V{ clipToWorld, eyeAbs };
    D3D11_TEXTURE2D_DESC desc{};
    colour.tex->GetDesc(&desc);
    vol::fog::Evaluate(Ctx(), colour.tex.Get(), desc, depth.srv.Get(), V, L, mode, 0.0f);
    return ReadbackU32(colour.tex.Get());
}

namespace
{
uint32_t PackR11G11B10(float r, float g, float b)
{
    auto f11 = [](float v, int mant) -> uint32_t {
        const uint16_t hf = FloatToHalf(v); // R11/G11/B10 = half with the sign dropped and the mantissa truncated
        const uint32_t e = (hf >> 10) & 0x1f, m = hf & 0x3ff;
        return (e << mant) | (m >> (10 - mant));
    };
    return f11(r, 6) | (f11(g, 6) << 11) | (f11(b, 5) << 22);
}
float UnpackChannel(uint32_t bits, int mant)
{
    const uint32_t e = bits >> mant, m = bits & ((1u << mant) - 1);
    return HalfToFloat(static_cast<uint16_t>((e << 10) | (m << (10 - mant))));
}
void Unpack(uint32_t c, float& r, float& g, float& b)
{
    r = UnpackChannel(c & 0x7ff, 6);
    g = UnpackChannel((c >> 11) & 0x7ff, 6);
    b = UnpackChannel((c >> 22) & 0x3ff, 5);
}

std::vector<uint32_t> TestColours(UINT w, UINT h)
{
    std::vector<uint32_t> c(static_cast<size_t>(w) * h);
    uint32_t s = 12345;
    for (auto& v : c)
    {
        s = s * 1664525u + 1013904223u;
        const float r = (s >> 8 & 1023) / 256.0f, g = (s >> 4 & 1023) / 300.0f, b = (s & 1023) / 700.0f;
        v = PackR11G11B10(r, g, b);
    }
    return c;
}

int CountDiff(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    if (a.size() != b.size())
        return -1;
    int n = 0;
    for (size_t i = 0; i < a.size(); ++i)
        n += a[i] != b[i] ? 1 : 0;
    return n;
}

const std::vector<std::pair<std::string, std::string>> kBase = { { "Jitter", "0" }, { "History", "0" }, { "Noise", "0" },
    { "WindX", "0" }, { "WindZ", "0" }, { "UseExposure", "0" }, { "Diagnostics", "0" } };

std::vector<std::pair<std::string, std::string>> With(std::vector<std::pair<std::string, std::string>> extra)
{
    auto v = kBase;
    v.insert(v.end(), extra.begin(), extra.end());
    return v;
}
}

bool ModulePresent() { return true; }

void ModuleInit()
{
    static bool once = false;
    if (once)
        return;
    once = true;
    vol::fog::Configure(&LogSink);
}

void ModuleCompositeSuite()
{
    ModuleInit();
    const Fixture* f = FindFixture("s3_b4");
    ModuleFrame fr(*f, 640, 360);
    const auto input = TestColours(640, 360);

    // Fog=0: Evaluate draws nothing
    WriteIni(With({ { "Fog", "0" } }));
    fr.ResetColour(input);
    Check(CountDiff(fr.Run(true), input) == 0, "module: Fog=0 leaves the colour bit-exact");
    // Density 0 (sun on, ambient on): every froxel is (0,0,0,0) -> T = 1, S = 0 -> bit-exact R11G11B10 passthrough
    WriteIni(With({ { "Density", "0" } }));
    fr.ResetColour(input);
    const int d0 = CountDiff(fr.Run(true), input);
    Check(d0 == 0, "module: Density=0 is a bit-exact passthrough (R11G11B10 TAA colour)", Fmt("%d px differ", d0));
    // Debug view 5 (transmittance) at density 0 must be exactly 1 everywhere
    fr.ResetColour(input);
    const auto t5 = fr.Run(true, nullptr, nullptr, 5);
    int notOne = 0;
    for (uint32_t c : t5)
    {
        float r, g, b;
        Unpack(c, r, g, b);
        notOne += (r != 1.0f || g != 1.0f || b != 1.0f) ? 1 : 0;
    }
    Check(notOne == 0, "module: Density=0 transmittance view is exactly 1", Fmt("%d px", notOne));

    // Sun direction (hard requirement, behavioural): fully lit atlas impossible here, so use a sky-only frame: every
    // pixel is sky (no receivers), anisotropy 0.9, ambient 0; the in-scatter must peak where the view ray points to
    // -ShadowLightDir. Use the debug view 4 (fog only) so the colour does not matter.
    {
        ModuleFrame sky(*f, 320, 180);
        std::fill(sky.rig.depth.begin(), sky.rig.depth.end(), 1.0f);
        std::vector<uint32_t> ones(sky.rig.depth.size(), 0xffffffu);
        sky.depth = MakeTex2D(320, 180, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_UNKNOWN,
            ones.data(), 320 * 4);
        // an empty atlas (all 1.0): nothing is shadowed
        std::fill(sky.rig.atlas.texels.begin(), sky.rig.atlas.texels.end(), 0xffffffu);
        sky.rig.atlasTex = MakeTex2D(4096, 4096, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
            DXGI_FORMAT_UNKNOWN, sky.rig.atlas.texels.data(), 4096 * 4);
        // a sun that is in view: pick the direction of a pixel near the screen centre as -ShadowLightDir
        const V3 toSun = Norm(Unproject(*f, 0.35, 0.2, 0.5) - Eye(*f));
        const float dir[3] = { static_cast<float>(-toSun.x), static_cast<float>(-toSun.y), static_cast<float>(-toSun.z) };
        WriteIni(With({ { "Density", "0.01" }, { "HeightFalloff", "0" }, { "Anisotropy", "0.9" }, { "AmbientIntensity", "0" },
            { "SunSaturation", "0" } }));
        sky.ResetColour(std::vector<uint32_t>(320 * 180, 0));
        const auto img = sky.Run(true, dir, nullptr, 4);
        double best = -1;
        UINT bx = 0, by = 0;
        for (UINT y = 0; y < 180; ++y)
            for (UINT x = 0; x < 320; ++x)
            {
                float r, g, b;
                Unpack(img[y * 320 + x], r, g, b);
                if (r + g + b > best)
                {
                    best = r + g + b;
                    bx = x;
                    by = y;
                }
            }
        const V3 ray = Norm(Unproject(*f, (bx + 0.5) / 320 * 2 - 1, 1 - (by + 0.5) / 180 * 2, 0.5) - Eye(*f));
        const double ang = AngleDeg(ray, toSun);
        Check(best > 0 && ang < 3.0, "module: in-scatter peaks toward -ShadowLightDir (fog light = the map's sun)",
            Fmt("peak at px (%u,%u), %.2f deg from -ShadowLightDir", bx, by, ang));
        Info(Fmt("sun-direction behavioural check: peak %.2f deg from L = -ShadowLightDir", ang));
    }
}

void ModuleRobustSuite()
{
    ModuleInit();
    const auto finiteImage = [](const std::vector<uint32_t>& img) {
        int bad = 0;
        for (uint32_t c : img)
        {
            float r, g, b;
            Unpack(c, r, g, b);
            bad += (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) ? 1 : 0;
        }
        return bad;
    };
    // Sunless Tomb capture (dummy dir, ShadowColor.w > 0) vs the same frame with Sun=0: identical.
    {
        const Fixture* t = FindFixture("s9_b20");
        ModuleFrame fr(*t, 320, 180);
        const auto in = TestColours(320, 180);
        WriteIni(With({ { "Density", "0.02" } }));
        fr.ResetColour(in);
        const auto a = fr.Run(true);
        WriteIni(With({ { "Density", "0.02" }, { "Sun", "0" } }));
        fr.ResetColour(in);
        const auto b = fr.Run(true);
        Check(CountDiff(a, b) == 0, "robust: Tomb capture (dummy dir, ShadowColor.w > 0) == Sun=0 (no sun term)",
            Fmt("%d px differ", CountDiff(a, b)));
        Check(CountDiff(a, in) > 0, "robust: Tomb still gets ambient fog", "");
        Check(finiteImage(a) == 0, "robust: Tomb output finite");
    }
    const Fixture* f = FindFixture("s3_b4");
    // ShadowColor 0 (the first-draw capture of s1_b2 / menus): sun off == Sun=0
    {
        ModuleFrame fr(*f, 320, 180);
        const auto in = TestColours(320, 180);
        const float zero[4] = { 0, 0, 0, 0 };
        WriteIni(With({ { "Density", "0.02" } }));
        fr.ResetColour(in);
        const auto a = fr.Run(true, nullptr, zero);
        WriteIni(With({ { "Density", "0.02" }, { "Sun", "0" } }));
        fr.ResetColour(in);
        const auto b = fr.Run(true, nullptr, zero);
        Check(CountDiff(a, b) == 0, "robust: ShadowColor (0,0,0,0) capture, no frame stats (fallback) switches the sun off",
            Fmt("%d px", CountDiff(a, b)));
    }
    // F6: the sunless rules are frame-wide (vol-fog.md section 6)
    {
        ModuleFrame fr(*f, 320, 180);
        const auto in = TestColours(320, 180);
        const float zero[4] = { 0, 0, 0, 0 };
        float wset[4] = { f->color[0], f->color[1], f->color[2], 0.1f };
        WriteIni(With({ { "Density", "0.02" }, { "Sun", "0" } }));
        fr.ResetColour(in);
        const auto sunOff = fr.Run(true);
        WriteIni(With({ { "Density", "0.02" } }));
        auto run = [&](uint32_t n, float rgb, float wfrac, const float* sc, bool jump = true) {
            fr.frameCascaded = n;
            fr.frameRgbMax = rgb;
            fr.frameWFrac = wfrac;
            fr.ResetColour(in);
            return fr.Run(true, nullptr, sc, 0, true, jump);
        };
        Check(CountDiff(run(348, 0.8f, 0.0f, zero), sunOff) > 0,
            "module (F6): captured draw ShadowColor 0 but frame max 0.8 (24 of 348 draws case) -> sun stays on");
        Check(CountDiff(run(348, 0.0f, 0.0f, nullptr), sunOff) == 0,
            "module (F6): ShadowColor.rgb 0 on every cascaded draw (frame max 0) -> sun off == Sun=0");
        Check(CountDiff(run(10, 0.8f, 0.4f, wset), sunOff) > 0,
            "module (F6): ShadowColor.w > 0 on 40% of the draws (incl. the captured one) -> sun on");
        Check(CountDiff(run(10, 0.8f, 0.6f, nullptr), sunOff) == 0,
            "module (F6): ShadowColor.w > 0 on 60% of the draws -> sunless (== Sun=0)");
        // strength follows the frame-wide max, not the captured draw: captured 0.4 vs 1.0 with the same frame max agree
        float c04[4] = { 0.4f, 0.4f, 0.4f, 0.0f }, c10[4] = { 1.0f, 1.0f, 1.0f, 0.0f };
        const auto s04 = run(20, 1.0f, 0.0f, c04), s10 = run(20, 1.0f, 0.0f, c10);
        Check(CountDiff(s04, s10) == 0, "module (F6): sun strength = frame-wide max(ShadowColor.rgb), not the captured draw's",
            Fmt("%d px differ (captured 0.4 vs 1.0, frame max 1.0)", CountDiff(s04, s10)));
        // hysteresis: the raw decision must hold 15 frames before the target flips (no camera jump = no snap)
        run(348, 0.8f, 0.0f, nullptr); // snap: on
        g_log.clear();
        for (int i = 0; i < 14; ++i)
            run(348, 0.0f, 0.0f, nullptr, false);
        auto offLogs = [] {
            return static_cast<int>(std::count_if(g_log.begin(), g_log.end(),
                [](const std::string& s) { return s.find("fog sun off") != std::string::npos; }));
        };
        const int after14 = offLogs();
        const auto frame14 = run(348, 0.0f, 0.0f, nullptr, false); // 15th frame
        const int after15 = offLogs();
        Check(after14 == 0 && after15 == 1, "module (F6): sun-off needs 15 consecutive sunless frames (hysteresis)",
            Fmt("off logs after 14 frames %d, after 15 %d", after14, after15));
        // a sunless burst shorter than 15 frames never turns the sun off
        run(348, 0.8f, 0.0f, nullptr); // snap: on
        g_log.clear();
        for (int i = 0; i < 20; ++i)
            run(348, (i % 7 == 3) ? 0.0f : 0.8f, 0.0f, nullptr, false);
        Check(offLogs() == 0, "module (F6): isolated sunless frames (1 in 7) never flip the sun off");
        (void)frame14;
        // while the hysteresis holds the sun on, does its strength hold too? (fog-only view, ~60 fps pacing)
        auto meanR = [](const std::vector<uint32_t>& img) {
            double s = 0;
            for (uint32_t c : img)
            {
                float r, g, b;
                Unpack(c, r, g, b);
                s += r;
            }
            return s / std::max<size_t>(img.size(), 1);
        };
        WriteIni(With({ { "Density", "0.02" }, { "AmbientIntensity", "0" } }));
        fr.frameCascaded = 348;
        fr.frameRgbMax = 0.8f;
        fr.ResetColour(in);
        const double ref = meanR(fr.Run(true, nullptr, nullptr, 4));
        double held = ref;
        fr.frameRgbMax = 0.0f;
        for (int i = 0; i < 10; ++i)
        {
            Sleep(16);
            fr.ResetColour(in);
            held = meanR(fr.Run(true, nullptr, nullptr, 4, true, false));
        }
        // scene change across a loading-screen gap: one frame, 0.3 s without frames, then the camera 5 km away
        // (bonfire warp). docs/vol-fog.md sections 6-7: the smoothed inputs and the sun decision snap on a scene change.
        fr.frameRgbMax = 0.8f;
        fr.ResetColour(in);
        fr.Run(true);
        g_log.clear();
        Sleep(300);
        fr.extraX += 5000.0f;
        fr.ResetColour(in);
        fr.Run(true, nullptr, nullptr, 0, true, false);
        const bool resetSeen = std::any_of(g_log.begin(), g_log.end(),
            [](const std::string& s) { return s.find("fog history reset") != std::string::npos; });
        Check(resetSeen, "module: a 5 km camera move after a 0.3 s frame gap (loading screen) is a scene change (snap)",
            "no 'fog history reset': the gap clears havePrev (vol_fog.cpp Evaluate, gap > 0.25) and the camera-jump test "
            "only runs when havePrev, so heightBase / colours / the sun decision ease instead of snapping");
        Info(Fmt("module (F6): after 10 sunless frames (~0.17 s) held on by the hysteresis, the sun in-scatter is at %.0f%% "
                 "(strength eases toward the frame max 0 with tau 0.5 s; vol_fog.cpp lastShadowColor = frameShadowRgbMax)",
            100.0 * (ref > 0 ? held / ref : 0)));
    }
    // Invalid capture, no atlas / sampler bound: no crash, finite, equals Sun=0 output
    {
        ModuleFrame fr(*f, 320, 180);
        const auto in = TestColours(320, 180);
        WriteIni(With({ { "Density", "0.02" } }));
        fr.ResetColour(in);
        const auto a = fr.Run(false, nullptr, nullptr, 0, false);
        Check(finiteImage(a) == 0, "robust: no capture + unbound atlas/sampler: output finite");
        WriteIni(With({ { "Density", "0.02" }, { "Sun", "0" } }));
        fr.ResetColour(in);
        const auto b = fr.Run(false, nullptr, nullptr, 0, false);
        Check(CountDiff(a, b) == 0, "robust: no capture == Sun=0", Fmt("%d px", CountDiff(a, b)));
        // valid capture but the atlas SRV missing: the module must not sample (ShadowFade.z = 0) -> also == Sun=0
        WriteIni(With({ { "Density", "0.02" } }));
        fr.ResetColour(in);
        const auto c = fr.Run(true, nullptr, nullptr, 0, false);
        Check(finiteImage(c) == 0 && CountDiff(c, b) == 0, "robust: valid capture without atlas SRV == Sun=0, finite",
            Fmt("%d px", CountDiff(c, b)));
    }
    // Resize: run at 640x360, then 1280x720 and 333x187 colour/depth; then a grid change through the ini
    {
        int bad = 0;
        for (const auto& sz : { std::pair<UINT, UINT>{ 640, 360 }, { 1280, 720 }, { 333, 187 }, { 640, 360 } })
        {
            ModuleFrame fr(*f, sz.first, sz.second);
            WriteIni(With({ { "Density", "0.02" }, { "History", "0.9" } }));
            fr.ResetColour(TestColours(sz.first, sz.second));
            const auto a = fr.Run(true);
            const auto b = fr.Run(true, nullptr, nullptr, 0, true, false); // second frame uses history
            bad += finiteImage(a) + finiteImage(b);
        }
        Check(bad == 0, "robust: resize 640x360 -> 1280x720 -> 333x187 -> 640x360 with history: finite", Fmt("%d px", bad));
        ModuleFrame fr(*f, 320, 180);
        int bad2 = 0;
        for (const char* g : { "32", "320", "37" })
        {
            WriteIni(With({ { "Density", "0.02" }, { "History", "0.9" }, { "GridX", g }, { "GridY", "17" }, { "GridZ", "16" } }));
            fr.ResetColour(TestColours(320, 180));
            bad2 += finiteImage(fr.Run(true)) + finiteImage(fr.Run(true, nullptr, nullptr, 0, true, false));
        }
        Check(bad2 == 0, "robust: grid change through the ini (32 / 320 / 37 x 17 x 16): finite", Fmt("%d px", bad2));
    }
    // A colour target that is not render-target bindable: skipped, untouched
    {
        ModuleFrame fr(*f, 64, 36);
        WriteIni(With({ { "Density", "0.02" } }));
        const auto in = TestColours(64, 36);
        fr.colour = MakeTex2D(64, 36, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_UNKNOWN, in.data(), 64 * 4);
        Check(CountDiff(fr.Run(true), in) == 0, "robust: non-RT colour is skipped and untouched");
    }
    WriteIni(kBase);
}
#else
bool ModulePresent() { return false; }
void ModuleInit() {}
void ModuleCompositeSuite() { Pending("module: vol::fog::Evaluate end to end", "src/vol_fog.cpp not present at harness build time"); }
void ModuleRobustSuite() { Pending("module: robustness through vol::fog::Evaluate", "src/vol_fog.cpp not present at harness build time"); }
#endif
}
