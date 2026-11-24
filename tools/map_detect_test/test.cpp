// Offline test of src/map_detect.cpp: MSB paths, the room-box lookup (real map_rooms.inc data, positions from
// the MSB player spawn points), and the Tick state machine (settle, debounce, loaded-map pool, room borders,
// loading screens, warps) on a fake player position and a fake clock. menu::SetCurrentMap and
// bonfire::SetCreateFileObserver are stubbed here.
//
// usage: map_detect_test.exe

#include "map_detect.h"
#include "map_names.h"

#include <windows.h>

#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace menu
{
std::vector<std::string> g_calls;
void SetCurrentMap(const char* mapKey, bool) { g_calls.emplace_back(mapKey ? mapKey : ""); }
} // namespace menu

namespace bonfire
{
bool SetCreateFileObserver(void (*)(const wchar_t*)) { return true; } // never hook the test process
} // namespace bonfire

namespace
{
int g_pass = 0, g_fail = 0;

void Check(bool ok, const std::string& what)
{
    std::cout << (ok ? "PASS " : "FAIL ") << what << "\n";
    (ok ? g_pass : g_fail)++;
}

int Index(const char* key)
{
    for (int i = 0; i < maps::kMapCount; ++i)
        if (std::strcmp(maps::kMaps[i].key, key) == 0)
            return i;
    return -1;
}

uint32_t Bit(const char* key) { return 1u << Index(key); }
constexpr uint32_t kAll = (1u << maps::kMapCount) - 1u;

struct Pos
{
    float x, y, z;
};
// MSB c0000_0000 (player spawn) positions; each classifies as its own map among all maps.
constexpr Pos kFirelink{ -47.4f, -59.8f, 53.3f };
constexpr Pos kBurg{ -47.8f, -21.8f, -35.6f };
constexpr Pos kDepths{ -99.1f, -57.7f, -10.7f };
constexpr Pos kAnorLondo{ 178.0f, 207.2f, 132.0f };
constexpr Pos kPainted{ -19.8f, 49.0f, 954.3f };
constexpr Pos kAsylum{ -13.8f, 184.8f, -44.5f };
// Inside a room of Anor Londo and a smaller room of the Duke's Archives (other world, same coordinates).
constexpr Pos kAnorDukeOverlap{ 217.6f, 200.4f, 398.6f };
constexpr Pos kNowhere{ 5000.0f, 5000.0f, 5000.0f };

std::string Name(int index) { return index >= 0 ? maps::kMaps[index].key : "none"; }
int Classify(const Pos& p, uint32_t pool) { return mapdetect::test::ClassifyPoint(p.x, p.y, p.z, pool); }

uint64_t g_now = 100000;
// Advance the fake clock in Tick-sized steps.
void Run(uint64_t ms, bool loaded, const Pos& p)
{
    for (uint64_t t = 0; t < ms; t += 250)
    {
        g_now += 250;
        mapdetect::test::SetNow(g_now);
        mapdetect::test::SetPlayer(loaded, p.x, p.y, p.z);
        mapdetect::Tick();
    }
}

void Msb(const wchar_t* name)
{
    mapdetect::test::MsbOpened((std::wstring(L"D:\\g\\map\\MapStudio\\") + name).c_str());
}

std::string Last() { return menu::g_calls.empty() ? "(none)" : menu::g_calls.back(); }
} // namespace

int wmain()
{
    // --- MSB paths ------------------------------------------------------------------------------------------
    using mapdetect::test::ParseMsbPath;
    Check(ParseMsbPath(L"D:\\game\\map\\MapStudio\\m10_01_00_00.msb") == Index("m10_01"), "MSB path m10_01_00_00.msb");
    Check(ParseMsbPath(L"map:/MapStudio/M12_00_00_01.MSB") == Index("m12_00"), "MSB path variant, upper case");
    Check(ParseMsbPath(L"D:\\game\\map\\MapStudio\\m99_99_98_00.msb") < 0 && ParseMsbPath(L"D:\\x\\foo.txt") < 0 &&
            ParseMsbPath(L"a.msb") < 0 && ParseMsbPath(nullptr) < 0,
        "non-map MSB, other files, short names, null rejected");

    // --- room lookup -------------------------------------------------------------------------------------------
    Check(mapdetect::test::RoomCount() == 749, "749 room boxes in the table, got " + std::to_string(mapdetect::test::RoomCount()));
    const struct
    {
        const char* key;
        Pos p;
    } spawns[] = { { "m10_02", kFirelink }, { "m10_01", kBurg }, { "m10_00", kDepths }, { "m15_01", kAnorLondo },
        { "m11_00", kPainted }, { "m18_01", kAsylum } };
    for (const auto& s : spawns)
        Check(Classify(s.p, kAll) == Index(s.key), std::string("spawn point classifies as ") + s.key + ", got " + Name(Classify(s.p, kAll)));
    Check(Classify(kAnorDukeOverlap, kAll) == Index("m17_00"), "overlap point among all maps: smallest box (m17_00), got " +
        Name(Classify(kAnorDukeOverlap, kAll)));
    Check(Classify(kAnorDukeOverlap, Bit("m15_01")) == Index("m15_01"), "overlap point with only Anor Londo loaded = m15_01");
    Check(Classify(kNowhere, kAll) < 0, "far point is in no room");
    Check(Classify(kFirelink, Bit("m15_01")) < 0, "Firelink point with only Anor Londo loaded is in no room");

    // --- state machine ---------------------------------------------------------------------------------------------
    mapdetect::test::UseFake(true);
    // Title screen -> load into Firelink; the game opens all three m10 maps.
    Run(3000, false, kNowhere);
    Msb(L"m10_00_00_00.msb");
    Msb(L"m10_01_00_00.msb");
    Msb(L"m10_01_00_00.msb"); // A->W duplicate: one open
    Msb(L"m10_02_00_00.msb");
    Run(1000, false, kNowhere);
    Run(2000, true, kFirelink);
    Check(menu::g_calls.empty(), "nothing reported before settle (1 s) + stable (1.5 s), got " + Last());
    Run(1500, true, kFirelink);
    Check(menu::g_calls.size() == 1 && Last() == "m10_02", "Firelink reported, got " + Last());

    // Walk into the Burg (seamless, no loading screen).
    size_t calls = menu::g_calls.size();
    Run(1000, true, kBurg);
    Check(menu::g_calls.size() == calls, "a new map is not reported before it has held 1.5 s");
    Run(1000, true, kBurg);
    Check(Last() == "m10_01", "walk into the Burg reported, got " + Last());

    // A brief step back over the border (less than 1.5 s) does nothing.
    calls = menu::g_calls.size();
    Run(1000, true, kFirelink);
    Run(3000, true, kBurg);
    Check(menu::g_calls.size() == calls, "a 1 s border crossing reports nothing");

    // Outside every room (jumping off, gaps between boxes): the last map stays.
    Run(10000, true, kNowhere);
    Check(menu::g_calls.size() == calls, "10 s outside every room reports nothing");

    // Death / bonfire rest on the same map: loading screen, then the same map -> nothing new.
    Run(4000, false, kNowhere);
    Msb(L"m10_01_00_00.msb");
    Run(5000, true, kBurg);
    Check(menu::g_calls.size() == calls, "same map after a loading screen reports nothing");

    // Bonfire warp to Anor Londo: the old m10 loads no longer count, only m15_01's.
    Run(5000, false, kNowhere);
    Msb(L"m15_01_00_00.msb");
    Run(1000, false, kNowhere);
    Run(3000, true, kAnorLondo);
    Check(Last() == "m15_01", "warp to Anor Londo reported, got " + Last());
    // A spot inside a smaller Duke's Archives box: the Archives are not loaded, so it stays Anor Londo.
    calls = menu::g_calls.size();
    Run(5000, true, kAnorDukeOverlap);
    Check(menu::g_calls.size() == calls, "overlap with an unloaded world (m17_00) keeps Anor Londo, got " + Last());
    // m10 positions are in no loaded room now.
    Run(5000, true, kFirelink);
    Check(menu::g_calls.size() == calls, "position of an unloaded map is ignored");

    // Painted World: entered through a loading screen.
    Run(3000, false, kNowhere);
    Msb(L"m11_00_00_00.msb");
    Run(4000, true, kPainted);
    Check(Last() == "m11_00", "Painted World reported, got " + Last());

    // No MSB seen during a load (unpacked-file hook missing): every map is searched.
    Run(5000, false, kNowhere);
    Run(4000, true, kAsylum);
    Check(Last() == "m18_01", "no MSB loads seen: all maps searched, Asylum reported, got " + Last());

    std::cout << "\n" << g_pass << " passed, " << g_fail << " failed\n";
    return g_fail == 0 ? 0 : 1;
}
