// Offline check of include/player_light.h (PlayerLightStrength). Not in CMake; build with the MSVC toolchain:
//   cl /nologo /std:c++20 /EHsc /W4 /I include tools\player_light_test\player_light_test.cpp /Fe:player_light_test.exe
#include "player_light.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{
int g_failures = 0;

void Check(bool ok, const char* what)
{
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    g_failures += ok ? 0 : 1;
}

// A slot-0 player light as recon saw it (R 8, w 0.138, p32 1, ~3 m from the camera), tag bytes set.
void Entry(float f[12])
{
    const float e[12] = { 1.25f, -0.5f, 2.75f, 0.138f, 1.1f, 0.9f, 0.6f, 8.0f, 1.0f, 0.3f, 0.0f, 0.0f };
    std::memcpy(f, e, sizeof(e));
    const uint32_t tags[2] = { 0x0000ffffu, 0x4f414c50u }; // byte 40 strengths, byte 44 'PLAO'
    std::memcpy(f + 10, tags, sizeof(tags));
}

bool SameExcept(const float* a, const float* b, int from, int to)
{
    for (int i = 0; i < 12; ++i)
        if ((i < from || i > to) && std::memcmp(a + i, b + i, 4) != 0)
            return false;
    return true;
}
}

int main()
{
    float ref[12], f[12];
    Entry(ref);

    Entry(f);
    Check(!playerlight::ScaleColour(f, 1.0f) && std::memcmp(f, ref, sizeof(f)) == 0, "strength 1: no write, bytes identical");

    Entry(f);
    Check(playerlight::ScaleColour(f, 0.0f) && f[4] == 0.0f && f[5] == 0.0f && f[6] == 0.0f && !std::signbit(f[4]),
        "strength 0: RGB = +0");
    Check(SameExcept(f, ref, 4, 6), "strength 0: position, w, radius, p32, tag bytes untouched");

    Entry(f);
    Check(playerlight::ScaleColour(f, 2.5f) && f[4] == 1.1f * 2.5f && f[5] == 0.9f * 2.5f && f[6] == 0.6f * 2.5f,
        "strength 2.5: RGB x 2.5");
    Check(SameExcept(f, ref, 4, 6), "strength 2.5: other fields untouched");

    Entry(f);
    f[5] = std::nanf("");
    float before[12];
    std::memcpy(before, f, sizeof(f));
    Check(!playerlight::ScaleColour(f, 2.0f) && std::memcmp(f, before, sizeof(f)) == 0, "non-finite colour: left alone");

    Check(playerlight::ParseStrength(L"") == 1.0f, "parse: empty = 1");
    Check(playerlight::ParseStrength(L"abc") == 1.0f, "parse: garbage = 1");
    Check(playerlight::ParseStrength(L"nan") == 1.0f && playerlight::ParseStrength(L"inf") == 1.0f, "parse: non-finite = 1");
    Check(playerlight::ParseStrength(L"1.0") == 1.0f, "parse: 1.0 = exactly 1 (no-op path)");
    Check(playerlight::ParseStrength(L"0.35") == 0.35f, "parse: 0.35");
    Check(playerlight::ParseStrength(L"-2") == 0.0f && playerlight::ParseStrength(L"9") == 4.0f, "parse: clamp 0..4");

    // --- Hero placement ---
    const auto near = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
    {
        float axis[2] = {};
        playerlight::Placement off{ false, 1.0f, 0.5f, 0.0f };
        Entry(f);
        Check(!playerlight::PlaceLight(f, off, axis) && std::memcmp(f, ref, sizeof(f)) == 0, "place disabled: no write");
        playerlight::Placement zero{ true, 0.0f, 0.0f, 0.0f };
        Check(!playerlight::PlaceLight(f, zero, axis) && std::memcmp(f, ref, sizeof(f)) == 0, "place all 0: no write");
    }
    {
        // light 4 m straight ahead (+z), 0.5 m below the camera
        float e[12] = { 0.0f, -0.5f, 4.0f };
        float axis[2] = {};
        playerlight::Placement p{ true, 1.0f, 0.6f, 0.0f };
        Check(playerlight::PlaceLight(e, p, axis) && near(e[0], 0.0f) && near(e[1], 0.1f) && near(e[2], 3.0f),
            "back 1 up 0.6: 1 m toward the camera, 0.6 m up");
        float g[12] = { 0.0f, -0.5f, 4.0f };
        playerlight::Placement rim{ true, -1.0f, 0.0f, 0.0f };
        Check(playerlight::PlaceLight(g, rim, axis) && near(g[2], 5.0f), "back -1: past the player");
        float s[12] = { 0.0f, 0.0f, 4.0f };
        playerlight::Placement side{ true, 0.0f, 0.0f, 0.5f };
        Check(playerlight::PlaceLight(s, side, axis) && near(s[0], 0.5f) && near(s[2], 4.0f), "side 0.5: across the view");
    }
    {
        // camera rotated: light along +x; back moves along -x (follows the camera axis, not world z)
        float e[12] = { 3.0f, 0.0f, 0.0f };
        float axis[2] = {};
        playerlight::Placement p{ true, 1.0f, 0.0f, 0.0f };
        Check(playerlight::PlaceLight(e, p, axis) && near(e[0], 2.0f) && near(e[2], 0.0f), "rotated camera: offset turns with it");
        // camera pushed into the light: keeps the last axis
        float c[12] = { 0.1f, 0.0f, 0.1f };
        Check(playerlight::PlaceLight(c, p, axis) && near(c[0], -0.9f) && near(c[2], 0.1f), "too close: last axis kept");
    }
    {
        float e[12] = { 0.0f, 0.0f, 4.0f };
        float axis[2] = {};
        playerlight::Placement big{ true, 1.5f, 1.5f, 1.5f };
        playerlight::PlaceLight(e, big, axis);
        const float moved = std::sqrt(e[0] * e[0] + e[1] * e[1] + (e[2] - 4.0f) * (e[2] - 4.0f));
        Check(near(moved, playerlight::kMaxMove), "total move clamped to kMaxMove");
        float n[12] = { std::nanf(""), 0.0f, 1.0f };
        Check(!playerlight::PlaceLight(n, big, axis), "non-finite position: left alone");
    }
    Check(playerlight::ParseOffset(L"", 0.8f) == 0.8f && playerlight::ParseOffset(L"x", 0.8f) == 0.8f, "offset parse: fallback");
    Check(playerlight::ParseOffset(L"-0.4", 0.0f) == -0.4f, "offset parse: -0.4");
    Check(playerlight::ParseOffset(L"5", 0.0f) == 1.5f && playerlight::ParseOffset(L"-5", 0.0f) == -1.5f, "offset parse: clamp");

    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "ALL PASS", g_failures);
    return g_failures ? 1 : 0;
}
