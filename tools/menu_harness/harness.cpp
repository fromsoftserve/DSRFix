// Offline harness for the in-game menu (src/menu/menu_overlay.cpp + the stub catalog).
// Creates a window, a D3D11 device and a flip-model swapchain, and drives the same entry points the DLL's
// Present hook uses (menu::Configure / menu::OnPresent / menu::SetOpen) against a scratch copy of the
// game-root dsr_*.ini files. Clicks and drags are posted as real window messages, so they go through the
// menu's window subclass and ImGui's Win32 backend. The game-root files are only read.
//
// usage: menu_harness.exe <game root> <scratch dir>

#include "map_names.h"
#include "menu.h"
#include <imgui.h>

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wincodec.h>
#include <wrl/client.h>

using QWORD = unsigned __int64; // NEXTRAWINPUTBLOCK (winuser.h) uses it; only some SDK headers define it

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace
{
fs::path g_scratch;
std::ofstream g_logFile;
int g_pass = 0, g_fail = 0;
HWND g_hwnd = nullptr;
ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11DeviceContext> g_context;
ComPtr<IDXGISwapChain> g_swapChain;
ComPtr<ID3D11Texture2D> g_background;
constexpr UINT kWidth = 1280, kHeight = 720;

void Log(const std::string& s)
{
    std::cout << "    | " << s << "\n";
    g_logFile << s << "\n";
    g_logFile.flush();
}

void Check(bool ok, const std::string& what)
{
    std::cout << (ok ? "PASS " : "FAIL ") << what << "\n";
    g_logFile << (ok ? "PASS " : "FAIL ") << what << "\n";
    (ok ? g_pass : g_fail)++;
}

std::string ReadBytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string W2A(const std::wstring& w)
{
    std::string s;
    for (const wchar_t c : w)
        s += c < 128 ? static_cast<char>(c) : '?';
    return s;
}

std::vector<std::string> Lines(const std::string& s)
{
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size())
    {
        const size_t nl = s.find('\n', start);
        const size_t end = nl == std::string::npos ? s.size() : nl + 1;
        out.push_back(s.substr(start, end - start));
        start = end;
    }
    return out;
}

std::string Strip(std::string l)
{
    while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
        l.pop_back();
    return l;
}

// Every scratch file's bytes, to check that an action changed only what it should.
std::map<std::string, std::string> Snapshot()
{
    std::map<std::string, std::string> m;
    for (const auto& e : fs::directory_iterator(g_scratch))
        if (e.path().extension() == ".ini")
            m[e.path().filename().string()] = ReadBytes(e.path());
    return m;
}

// expected: file -> lines (without line ending) that must be the only differences vs `before`, in order.
// Each changed line keeps its original line ending. Every other file must be byte-identical.
bool OnlyChanged(const std::map<std::string, std::string>& before, const std::map<std::string, std::vector<std::string>>& expected,
    const std::string& what)
{
    const auto after = Snapshot();
    bool ok = true;
    std::string detail;
    for (const auto& [name, bytes] : after)
    {
        const auto b = before.find(name);
        const auto x = expected.find(name);
        if (b == before.end())
        {
            ok = false;
            detail += " new file " + name + ";";
            continue;
        }
        if (x == expected.end())
        {
            if (bytes != b->second)
            {
                ok = false;
                detail += " " + name + " changed unexpectedly;";
            }
            continue;
        }
        const auto la = Lines(b->second), lb = Lines(bytes);
        if (la.size() != lb.size())
        {
            ok = false;
            detail += " " + name + " line count " + std::to_string(la.size()) + " -> " + std::to_string(lb.size()) + ";";
            continue;
        }
        std::vector<std::string> changed;
        for (size_t i = 0; i < la.size(); ++i)
            if (la[i] != lb[i])
            {
                changed.push_back(Strip(lb[i]));
                const bool endingKept = (la[i].size() >= 2 && la[i][la[i].size() - 2] == '\r') ==
                    (lb[i].size() >= 2 && lb[i][lb[i].size() - 2] == '\r');
                if (!endingKept)
                {
                    ok = false;
                    detail += " " + name + " line " + std::to_string(i + 1) + " ending changed;";
                }
            }
        if (changed != x->second)
        {
            ok = false;
            detail += " " + name + " changed lines {";
            for (const auto& c : changed)
                detail += " '" + c + "'";
            detail += " } expected {";
            for (const auto& c : x->second)
                detail += " '" + c + "'";
            detail += " };";
        }
        else
        {
            for (const auto& c : changed)
                detail += " " + name + ": '" + c + "';";
        }
    }
    for (const auto& [name, bytes] : before)
        if (!after.contains(name))
        {
            ok = false;
            detail += " " + name + " deleted;";
        }
    Check(ok, what + " -- only the expected lines changed:" + (detail.empty() ? " (no changes)" : detail));
    return ok;
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_DESTROY)
        PostQuitMessage(0);
    return DefWindowProcW(h, m, w, l);
}

bool CreateWindowAndDevice()
{
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = &WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"menu_harness";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    RECT r{ 0, 0, static_cast<LONG>(kWidth), static_cast<LONG>(kHeight) };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"menu harness", WS_OVERLAPPEDWINDOW, -20000, -20000, r.right - r.left,
        r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_hwnd)
        return false;
    // Off-screen and never activated: the real mouse and keyboard cannot reach it, only the posted messages do.
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferDesc.Width = kWidth;
    sd.BufferDesc.Height = kHeight;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.OutputWindow = g_hwnd;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    HRESULT hr = E_FAIL;
    for (const D3D_DRIVER_TYPE type : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP })
    {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &g_swapChain,
            &g_device, nullptr, &g_context);
        if (SUCCEEDED(hr))
        {
            Log(std::string("device: ") + (type == D3D_DRIVER_TYPE_HARDWARE ? "hardware" : "WARP"));
            break;
        }
    }
    if (FAILED(hr))
        return false;

    // A busy "scene" behind the menu, so the transparency is visible in the screenshot.
    std::vector<uint32_t> pixels(static_cast<size_t>(kWidth) * kHeight);
    for (UINT y = 0; y < kHeight; ++y)
        for (UINT x = 0; x < kWidth; ++x)
        {
            const float t = static_cast<float>(y) / kHeight;
            uint32_t rr = static_cast<uint32_t>(40 + 120 * t), gg = static_cast<uint32_t>(70 + 60 * t), bb = static_cast<uint32_t>(150 - 90 * t);
            if (((x / 64) + (y / 64)) % 2 == 0)
            {
                rr = rr * 3 / 4;
                gg = gg * 3 / 4;
                bb = bb * 3 / 4;
            }
            if ((x + y) % 97 < 3)
                rr = gg = bb = 230;
            pixels[static_cast<size_t>(y) * kWidth + x] = 0xFF000000u | (rr << 16) | (gg << 8) | bb;
        }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = kWidth;
    td.Height = kHeight;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    D3D11_SUBRESOURCE_DATA init{ pixels.data(), kWidth * 4, 0 };
    return SUCCEEDED(g_device->CreateTexture2D(&td, &init, &g_background));
}

void Pump()
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        // The posted mouse moves are synthetic: the real cursor is elsewhere, so TrackMouseEvent answers each one
        // with WM_MOUSELEAVE, which would drop ImGui's mouse position. Not an issue with a real mouse.
        if (msg.message == WM_MOUSELEAVE)
            continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

// One game frame: messages, the "scene", the menu (as the Present hook does), Present.
void Frame(int count = 1)
{
    for (int i = 0; i < count; ++i)
    {
        Pump();
        ComPtr<ID3D11Texture2D> bb;
        g_swapChain->GetBuffer(0, IID_PPV_ARGS(&bb));
        g_context->CopyResource(bb.Get(), g_background.Get());
        menu::OnPresent(g_swapChain.Get());
        g_swapChain->Present(0, 0);
    }
}

// Renders a frame and saves the back buffer (before Present) as a PNG.
bool Screenshot(const fs::path& file)
{
    Pump();
    ComPtr<ID3D11Texture2D> bb;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&bb));
    g_context->CopyResource(bb.Get(), g_background.Get());
    menu::OnPresent(g_swapChain.Get());
    D3D11_TEXTURE2D_DESC td{};
    bb->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(g_device->CreateTexture2D(&td, nullptr, &staging)))
        return false;
    g_context->CopyResource(staging.Get(), bb.Get());
    g_swapChain->Present(0, 0);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(g_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;
    std::vector<BYTE> rgba(static_cast<size_t>(td.Width) * td.Height * 4);
    for (UINT y = 0; y < td.Height; ++y)
    {
        std::memcpy(&rgba[static_cast<size_t>(y) * td.Width * 4], static_cast<const BYTE*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
            static_cast<size_t>(td.Width) * 4);
        for (UINT x = 0; x < td.Width; ++x)
            rgba[(static_cast<size_t>(y) * td.Width + x) * 4 + 3] = 255; // opaque PNG (alpha in the back buffer is meaningless)
    }
    g_context->Unmap(staging.Get(), 0);

    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    const bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(td.Width, td.Height)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
        format == GUID_WICPixelFormat32bppBGRA &&
        SUCCEEDED(frame->WritePixels(td.Height, td.Width * 4, static_cast<UINT>(rgba.size()), rgba.data())) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    Log("screenshot " + file.string() + (ok ? "" : " FAILED"));
    return ok;
}

bool Rect(const std::string& id, float r[4])
{
    if (menu::test::ItemRect(id, r))
        return true;
    Check(false, "widget '" + id + "' found on screen");
    return false;
}

void Post(UINT msg, WPARAM w, int x, int y) { PostMessageW(g_hwnd, msg, w, MAKELPARAM(x, y)); }

void MoveTo(int x, int y)
{
    Post(WM_MOUSEMOVE, 0, x, y);
    Frame();
}

bool Click(const std::string& id, float fx = 0.5f)
{
    float r[4];
    if (!Rect(id, r))
        return false;
    const int x = static_cast<int>(r[0] + (r[2] - r[0]) * fx), y = static_cast<int>((r[1] + r[3]) * 0.5f);
    MoveTo(x, y);
    Post(WM_LBUTTONDOWN, MK_LBUTTON, x, y);
    Frame(2);
    const ImGuiIO& io = ImGui::GetIO();
    if (GetEnvironmentVariableW(L"MENU_HARNESS_DEBUG", nullptr, 0) > 0)
        Log("click " + id + " at " + std::to_string(x) + "," + std::to_string(y) + ": imgui mouse " + std::to_string(io.MousePos.x) + "," +
            std::to_string(io.MousePos.y) + " down " + std::to_string(io.MouseDown[0]) + " hoveredWin " + std::to_string(io.WantCaptureMouse));
    Post(WM_LBUTTONUP, 0, x, y);
    Frame(3);
    return true;
}

bool Drag(const std::string& id, float from, float to)
{
    float r[4];
    if (!Rect(id, r))
        return false;
    const int y = static_cast<int>((r[1] + r[3]) * 0.5f);
    auto xAt = [&](float f) { return static_cast<int>(r[0] + (r[2] - r[0]) * f); };
    MoveTo(xAt(from), y);
    Post(WM_LBUTTONDOWN, MK_LBUTTON, xAt(from), y);
    Frame(2);
    for (int i = 1; i <= 8; ++i)
    {
        const int x = xAt(from + (to - from) * i / 8.0f);
        Post(WM_MOUSEMOVE, MK_LBUTTON, x, y);
        Frame();
        Sleep(30); // lets the 150 ms write throttle fire during the drag
    }
    Post(WM_LBUTTONUP, 0, xAt(to), y);
    Frame(3);
    return true;
}

void Key(UINT vk)
{
    const UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    PostMessageW(g_hwnd, WM_KEYDOWN, vk, 1 | (static_cast<LPARAM>(scan) << 16));
    Frame(4);
    PostMessageW(g_hwnd, WM_KEYUP, vk, 1 | (static_cast<LPARAM>(scan) << 16) | (1LL << 30) | (1LL << 31));
    Frame(2);
}

void Type(const wchar_t* text)
{
    for (const wchar_t* c = text; *c; ++c)
        PostMessageW(g_hwnd, WM_CHAR, *c, 1);
    Frame(3);
}

std::string Ini(const fs::path& file, const wchar_t* section, const wchar_t* key)
{
    wchar_t b[256]{};
    GetPrivateProfileStringW(section, key, L"<absent>", b, 256, file.c_str());
    return W2A(b);
}

std::string V(const char* id) { return W2A(menu::test::Value(id)); }
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 3)
    {
        std::cout << "usage: menu_harness <game root> <scratch dir>\n";
        return 2;
    }
    std::cout << std::unitbuf;
    const fs::path gameRoot = argv[1];
    g_scratch = argv[2];
    std::error_code ec;
    fs::create_directories(g_scratch, ec);
    for (const auto& e : fs::directory_iterator(g_scratch))
        if (e.path().extension() == ".ini" || e.path().extension() == ".png" || e.path().filename() == "harness.log")
            fs::remove(e.path(), ec);
    fs::remove_all(g_scratch / "dsr_maps", ec); // per-map profiles of the previous run
    g_logFile.open(g_scratch / "harness.log");

    // Copy the game-root inis (read only); remember their bytes to prove they were never written.
    std::map<std::string, std::string> gameFiles;
    const bool hadMenuIni = fs::exists(gameRoot / "dsr_menu.ini");
    for (const auto& e : fs::directory_iterator(gameRoot))
    {
        const std::string name = e.path().filename().string();
        if (e.path().extension() == ".ini" && (name.rfind("dsr_", 0) == 0 || name == "dsrfix.ini") && name != "dsr_menu.ini")
        {
            gameFiles[name] = ReadBytes(e.path());
            fs::copy_file(e.path(), g_scratch / name, fs::copy_options::overwrite_existing);
        }
    }
    // Before the first run of dsrfix.dll the game root has only the old dsr_dlaa.ini: stand in for the migrated file.
    if (!fs::exists(g_scratch / "dsrfix.ini"))
        std::ofstream(g_scratch / "dsrfix.ini", std::ios::binary) << "[Core]\r\nJitter=1\r\nForceVsync=1\r\nEffects=1\r\n";
    Log("copied " + std::to_string(gameFiles.size()) + " game-root inis to " + g_scratch.string());
    const auto original = Snapshot();

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (!CreateWindowAndDevice())
    {
        std::cout << "FAIL could not create the window / D3D11 device\n";
        return 1;
    }
    menu::test::RecordRects(true);
    const fs::path menuIni = g_scratch / "dsr_menu.ini";

#ifdef MENU_HARNESS_REAL_CATALOG
    // --- smoke run with lane 1's catalog: every category drawn, nothing written but dsr_menu.ini -----------------
    {
        menu::Configure(g_scratch, &Log);
        const auto before = Snapshot();
        menu::SetOpen(true);
        Frame(4);
        Check(menu::IsOpen(), "real catalog: menu opens");
        int n = 0;
        const char* const* cats = menu::CategoryOrder(&n);
        int presetCount = 0;
        const menu::Preset* presets = menu::Presets(&presetCount);
        for (int i = 0; i < presetCount; ++i)
            Log(std::string("preset ") + presets[i].id + " -> " + menu::test::PresetLabel(presets[i].id));
        Click("advanced", 0.1f);
        for (int i = 0; i < n; ++i)
        {
            const bool clicked = Click(std::string("cat.") + cats[i]);
            Frame(2);
            Check(clicked && menu::test::Category() == cats[i], std::string("category '") + cats[i] + "' shown");
            std::string file = cats[i];
            for (char& c : file)
                if (!isalnum(static_cast<unsigned char>(c)))
                    c = '_';
            Screenshot(g_scratch / ("real_" + std::to_string(i) + "_" + file + ".png"));
        }
        Check(menu::test::RestartPendingCount() == 0, "real catalog: no restart notice without changes");
        std::map<std::string, std::vector<std::string>> menuOnly;
        menu::SetOpen(false);
        Frame(3);
        auto after = Snapshot();
        after.erase("dsr_menu.ini");
        auto b2 = before;
        b2.erase("dsr_menu.ini");
        Check(after == b2, "real catalog: browsing every category wrote no feature ini");
        menu::Shutdown();
        bool untouched = true;
        for (const auto& [name, bytes] : gameFiles)
            untouched &= ReadBytes(gameRoot / name) == bytes;
        Check(untouched, "game-root inis untouched");
        std::cout << "\n" << g_pass << " passed, " << g_fail << " failed\n";
        g_logFile << g_pass << " passed, " << g_fail << " failed\n";
        return g_fail == 0 ? 0 : 1;
    }
#endif
    const fs::path volIni = g_scratch / "dsr_vol.ini", coreIni = g_scratch / "dsrfix.ini";

    // --- startup -----------------------------------------------------------------------------------------
    menu::Configure(g_scratch, &Log);
    Check(fs::exists(menuIni), "dsr_menu.ini created when missing");
    Check(Ini(menuIni, L"Menu", L"Opacity") == "0.75" && Ini(menuIni, L"Menu", L"Hotkey") == "192" &&
            Ini(menuIni, L"Menu", L"Enabled") == "1", "dsr_menu.ini defaults: Opacity=0.75 Hotkey=192 Enabled=1");
    Check(std::fabs(menu::test::Opacity() - 0.75f) < 1e-4f, "opacity default 0.75");
    auto snap = Snapshot();
    Frame(5);
    Check(!menu::IsOpen() && (menu::test::HooksInstalled() & 1u) == 0 && ImGui::GetCurrentContext() == nullptr,
        "closed: no ImGui context / window subclass until the first open");
    Check((menu::test::HooksInstalled() & (16u | 32u | 8u)) == (16u | 32u | 8u),
        "input hooks (user32, raw input, message loop) installed at Configure, pass-through while closed");
    {
        PostMessageW(g_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(5, 5));
        MSG m{};
        const BOOL got = PeekMessageW(&m, g_hwnd, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_REMOVE);
        Check(got && m.message == WM_MOUSEMOVE, "closed: the message loop sees WM_MOUSEMOVE unchanged");
    }

    // --- open ----------------------------------------------------------------------------------------------
    menu::SetOpen(true);
    Frame(4);
    Check(menu::IsOpen(), "menu opens");
    const unsigned hooks = menu::test::HooksInstalled();
    Check((hooks & 1u) && (hooks & 2u) && (hooks & 8u), "window subclass + DirectInput + user32 hooks installed (bits 0x" +
        [&] { char t[8]; std::snprintf(t, 8, "%X", hooks); return std::string(t); }() + ")");
    OnlyChanged(snap, {}, "opening the menu and reading every ini");

    // --- category ------------------------------------------------------------------------------------------
    snap = Snapshot();
    Click("cat.Atmosphere");
    Check(menu::test::Category() == "Atmosphere", "clicking a category selects it");
    OnlyChanged(snap, { { "dsr_menu.ini", { "Category=Atmosphere" } } }, "category persisted");

    // --- preset matching -------------------------------------------------------------------------------------
    Check(menu::test::PresetLabel("preset.fog") == "Shafts", "preset.fog matches 'Shafts' (Enabled=1 Density=0.0005 SunIntensity=6), got '" +
        menu::test::PresetLabel("preset.fog") + "'");
    Check(menu::test::PresetLabel("preset.ao") == "Mod AO", "preset.ao matches 'Mod AO', got '" + menu::test::PresetLabel("preset.ao") + "'");
    Screenshot(g_scratch / "menu_atmosphere.png");

    // --- show advanced ---------------------------------------------------------------------------------------
    snap = Snapshot();
    float r[4];
    Check(!menu::test::ItemRect("set.vol.Diagnostics", r), "advanced setting hidden by default");
    Click("advanced", 0.1f);
    Frame();
    Check(menu::test::ItemRect("set.vol.Diagnostics", r), "'Show advanced' reveals advanced settings");
    OnlyChanged(snap, { { "dsr_menu.ini", { "ShowAdvanced=1" } } }, "ShowAdvanced persisted");

    // --- checkbox ----------------------------------------------------------------------------------------------
    snap = Snapshot();
    Click("set.vol.Diagnostics", 0.02f);
    Check(V("vol.Diagnostics") == "1", "checkbox click sets vol.Diagnostics=1");
    OnlyChanged(snap, { { "dsr_vol.ini", { "Diagnostics=1" } } }, "checkbox write");
    Click("set.vol.Diagnostics", 0.02f);
    Check(ReadBytes(volIni) == original.at("dsr_vol.ini"), "unticking again restores dsr_vol.ini byte-identically");

    // --- slider drag -----------------------------------------------------------------------------------------
    snap = Snapshot();
    Drag("set.vol.SunIntensity", 0.15f, 0.65f);
    {
        const double v = std::stod(V("vol.SunIntensity"));
        const double steps = v / 0.1;
        Check(v > 0.0 && v <= 20.0 && std::fabs(v - 6.0) > 0.05 && std::fabs(steps - std::round(steps)) < 1e-6,
            "slider drag: SunIntensity " + V("vol.SunIntensity") + " (in range, on the 0.1 step, changed)");
        OnlyChanged(snap, { { "dsr_vol.ini", { "SunIntensity=" + V("vol.SunIntensity") } } }, "slider write");
        Check(menu::test::PresetLabel("preset.fog") == "Custom", "preset.fog shows 'Custom' after the drag");
    }

    // --- preset apply ------------------------------------------------------------------------------------------
    Click("preset.preset.fog");
    Click("opt.1"); // Shafts
    Check(menu::test::PresetLabel("preset.fog") == "Shafts", "choosing preset 'Shafts' matches again");
    Check(ReadBytes(volIni) == original.at("dsr_vol.ini"), "preset 'Shafts' leaves dsr_vol.ini byte-identical to the original");
    snap = Snapshot();
    Click("preset.preset.fog");
    Click("opt.2"); // Thick
    Check(menu::test::PresetLabel("preset.fog") == "Thick", "choosing preset 'Thick' -> label 'Thick'");
    OnlyChanged(snap, { { "dsr_vol.ini", { "Density=0.004", "SunIntensity=4" } } }, "preset writes its keys");
    Click("preset.preset.fog");
    Click("opt.1");
    Check(ReadBytes(volIni) == original.at("dsr_vol.ini"), "back to 'Shafts': dsr_vol.ini byte-identical");

    // --- Ctrl+click typing ---------------------------------------------------------------------------------------
    Click("cat.Post-processing");
    snap = Snapshot();
    if (Rect("set.tm.ExposureEV", r))
    {
        const int x = static_cast<int>((r[0] + r[2]) * 0.5f), y = static_cast<int>((r[1] + r[3]) * 0.5f);
        MoveTo(x, y);
        menu::test::SetCtrl(true);
        Frame(3);
        Post(WM_LBUTTONDOWN, MK_LBUTTON | MK_CONTROL, x, y);
        Frame(3);
        Post(WM_LBUTTONUP, MK_CONTROL, x, y);
        Frame(3);
        Log(std::string("Ctrl+click opened the text field: ") + (ImGui::GetIO().WantTextInput ? "yes" : "no"));
        menu::test::SetCtrl(false);
        Frame(3);
        Type(L"1.5");
        const bool typing = ImGui::GetIO().WantTextInput;
        Key(VK_RETURN);
        Frame(2);
        if (ImGui::GetIO().WantTextInput)
        {
            // Seen in about 1 run of 5 with synthetic messages: the first Enter does not validate. Pressing it
            // again does; logged so the flake stays visible.
            Log("Enter did not close the text field; pressing Enter again");
            Key(VK_RETURN);
            Frame(2);
        }
        Log(std::string("typing field active before Enter: ") + (typing ? "yes" : "no") + ", after: " +
            (ImGui::GetIO().WantTextInput ? "yes" : "no"));
    }
    Check(V("tm.ExposureEV") == "1.5", "Ctrl+click and typing 1.5 sets tm.ExposureEV, got " + V("tm.ExposureEV"));
    OnlyChanged(snap, { { "dsr_tonemap.ini", { "ExposureEV=1.5" } } }, "typed value write");

    // --- per-setting reset -------------------------------------------------------------------------------------
    snap = Snapshot();
    Click("reset.tm.ExposureEV");
    Check(V("tm.ExposureEV") == "0", "Reset puts tm.ExposureEV back to its default 0");
    OnlyChanged(snap, { { "dsr_tonemap.ini", { "ExposureEV=0" } } }, "reset write");

    // --- restart notice ----------------------------------------------------------------------------------------
    Click("cat.Anti-aliasing");
    Check(menu::test::RestartPendingCount() == 0, "no restart notice before a change");
    snap = Snapshot();
    Click("set.core.ForceVsync", 0.02f);
    Check(menu::test::RestartPending("core.ForceVsync") && menu::test::RestartPendingCount() == 1,
        "changing a Restart setting (ForceVsync) shows the restart notice + banner count 1");
    OnlyChanged(snap, { { "dsrfix.ini", { "ForceVsync=0" } } }, "restart setting write");
    Screenshot(g_scratch / "menu_restart_notice.png");
    Click("set.core.ForceVsync", 0.02f);
    Check(!menu::test::RestartPending("core.ForceVsync") && menu::test::RestartPendingCount() == 0,
        "changing it back to the startup value clears the notice");
    Check(ReadBytes(coreIni) == original.at("dsrfix.ini"), "dsrfix.ini byte-identical after the round trip");

    // --- external edit picked up while open (1 s re-read) ---------------------------------------------------------
    WritePrivateProfileStringW(L"Core", L"MaxFeatureLevel", L"1", coreIni.c_str()); // another tool edits the ini
    for (int i = 0; i < 30; ++i)
    {
        Frame();
        Sleep(45);
    }
    Check(V("core.MaxFeatureLevel") == "1", "external edit (MaxFeatureLevel=1, key absent at start) picked up within ~1.3 s");
    Check(menu::test::RestartPending("core.MaxFeatureLevel"), "...and flagged 'Restart the game to apply' (startup = default 3)");
    snap = Snapshot();
    Click("reset.core.MaxFeatureLevel");
    Check(V("core.MaxFeatureLevel") == "3" && !menu::test::RestartPending("core.MaxFeatureLevel"),
        "Reset -> 3 clears the notice");
    OnlyChanged(snap, { { "dsrfix.ini", { "MaxFeatureLevel=3" } } }, "reset of an appended key");

    // --- missing ini -----------------------------------------------------------------------------------------------
    Click("cat.Test");
    Frame(3);
    Check(menu::test::ItemRect("set.test.Missing", r) && V("test.Missing") == "0.5",
        "setting in a missing ini renders with its default 0.5");
    Check(!fs::exists(g_scratch / "dsr_menu_missing_test.ini"), "missing ini is not created by viewing it");

    // --- category reset ----------------------------------------------------------------------------------------
    static std::vector<std::string> writes; // the write listener core.cpp uses for the [RCMerge] End-key reload
    menu::SetWriteListener([](const wchar_t* file, const wchar_t* section, const wchar_t* key) {
        writes.push_back(W2A(file) + " [" + W2A(section) + "] " + W2A(key));
    });
    Click("cat.Lighting");
    Drag("set.ao.Power", 0.5f, 0.9f);
    snap = Snapshot();
    Click("resetcat");
    Frame(2);
    Click("resetcat.confirm");
    Check(V("ao.Power") == "2" && V("rcm.OcclusionStrength") == "1" && V("rcm.BounceGain") == "1",
        "category reset: AO power 2, RC occlusion 1, bounce 1 (the stub defaults)");
    Check(Ini(g_scratch / "dsr_rc.ini", L"AO", L"Power") == "2", "dsr_rc.ini Power back to 2");
    {
        std::string all;
        for (const auto& w : writes)
            all += " '" + w + "'";
        const auto count = [&](const std::string& s) { return std::count(writes.begin(), writes.end(), s); };
        Check(writes.size() == 4 && count("dsr_rc.ini [AO] Power") == 2 && count("dsr_rc.ini [RCMerge] OcclusionStrength") == 1 &&
                count("dsr_rc.ini [RCMerge] BounceGain") == 1,
            "write listener called once per ini write (drag + 3 resets):" + all);
    }
    menu::SetWriteListener(nullptr);
    {
        auto lines = Lines(ReadBytes(g_scratch / "dsr_rc.ini"));
        const auto orig = Lines(original.at("dsr_rc.ini"));
        std::vector<std::string> changed;
        for (size_t i = 0; i < std::min(lines.size(), orig.size()); ++i)
            if (lines[i] != orig[i])
                changed.push_back(Strip(lines[i]));
        Check(lines.size() == orig.size() && changed == std::vector<std::string>{ "OcclusionStrength=1", "BounceGain=1" },
            "dsr_rc.ini vs original: only OcclusionStrength=1 and BounceGain=1 differ");
    }
    Screenshot(g_scratch / "menu_lighting.png");

    // --- opacity ---------------------------------------------------------------------------------------------------
    snap = Snapshot();
    Drag("opacity", 0.69f, 0.2f);
    const float opacity = menu::test::Opacity();
    Check(opacity > 0.2f && opacity < 0.6f, "opacity slider drag -> " + std::to_string(opacity));
    Screenshot(g_scratch / "menu_opacity.png");
    menu::SetOpen(false);
    Frame(3);
    Check(!menu::IsOpen(), "SetOpen(false) closes");
    wchar_t t[32];
    swprintf_s(t, L"%.2f", static_cast<double>(opacity));
    std::wstring expectedOpacity = t;
    while (expectedOpacity.back() == L'0')
        expectedOpacity.pop_back();
    if (expectedOpacity.back() == L'.')
        expectedOpacity.pop_back();
    OnlyChanged(snap, { { "dsr_menu.ini", { "Opacity=" + W2A(expectedOpacity) } } }, "opacity persisted to dsr_menu.ini");
    menu::Shutdown();
    menu::Configure(g_scratch, &Log);
    Check(std::fabs(menu::test::Opacity() - std::stof(W2A(expectedOpacity))) < 1e-4f && menu::test::Category() == "Lighting",
        "after a restart: opacity " + std::to_string(menu::test::Opacity()) + " and category '" + menu::test::Category() + "' restored");

    // --- Esc closes ---------------------------------------------------------------------------------------------
    menu::SetOpen(true);
    Frame(3);
    Key(VK_ESCAPE);
    Check(!menu::IsOpen(), "Esc closes the menu");

    // --- game-style input paths while open ("splitter") -----------------------------------------------------------
    {
        menu::test::TreatAllCallersAsGame(true); // from here the harness's PeekMessage / GetMessage / raw reads are "the game"
        menu::SetOpen(true);
        Frame(3);
        const ImGuiIO& io = ImGui::GetIO();
        const unsigned peekBefore = menu::test::DiagTotal("PeekMessage(mouse msg)");
        PostMessageW(g_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(400, 300));
        MSG m{};
        BOOL got = PeekMessageW(&m, g_hwnd, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_REMOVE);
        Check(got && m.message == WM_NULL, "game PeekMessage: WM_MOUSEMOVE comes back as WM_NULL");
        Frame(2);
        Check(io.MousePos.x == 400.0f && io.MousePos.y == 300.0f, "...and ImGui still got the move (mouse " +
            std::to_string(io.MousePos.x) + "," + std::to_string(io.MousePos.y) + ")");
        Check(menu::test::DiagTotal("PeekMessage(mouse msg)") > peekBefore, "diagnostic counted PeekMessage(mouse msg)");
        PostMessageW(g_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(420, 310));
        got = GetMessageW(&m, g_hwnd, WM_MOUSEMOVE, WM_MOUSEMOVE);
        Frame(2);
        Check(got > 0 && m.message == WM_NULL && io.MousePos.x == 420.0f && io.MousePos.y == 310.0f,
            "game GetMessage: WM_NULL for the game, move reached ImGui");
        PostMessageW(g_hwnd, WM_INPUT, RIM_INPUT, 0x12345); // a fake handle: only the diversion is checked
        got = PeekMessageW(&m, g_hwnd, WM_INPUT, WM_INPUT, PM_REMOVE);
        Check(got && m.message == WM_NULL, "game PeekMessage: WM_INPUT comes back as WM_NULL");
        // Clicks still work when the "game" pumps the messages (Frame's pump now counts as the game).
        Click("cat.Reflections");
        Check(menu::test::Category() == "Reflections", "click through the game's message loop still drives the menu");
        long frozen[2];
        POINT p{};
        GetCursorPos(&p);
        Check(menu::test::FrozenCursor(frozen) && p.x == frozen[0] && p.y == frozen[1], "game GetCursorPos returns the frozen position");
        CURSORINFO ci{ sizeof(ci) };
        Check(GetCursorInfo(&ci) && ci.ptScreenPos.x == frozen[0] && ci.ptScreenPos.y == frozen[1],
            "game GetCursorInfo returns the frozen position");

        // Raw mouse reads: zeroed for the game; buttons reach ImGui when no legacy mouse messages arrive.
        PostMessageW(g_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(20, 700)); // park the cursor outside the menu window
        Frame(2);
        Sleep(1100); // no legacy mouse message for > 1 s: raw buttons feed ImGui
        RAWINPUT ri{};
        ri.header.dwType = RIM_TYPEMOUSE;
        ri.header.dwSize = sizeof(RAWINPUT);
        ri.data.mouse.lLastX = 37;
        ri.data.mouse.lLastY = -12;
        ri.data.mouse.usButtonFlags = RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_WHEEL;
        ri.data.mouse.usButtonData = static_cast<USHORT>(WHEEL_DELTA);
        const unsigned changed = menu::test::FilterRawInput(&ri, 1, false);
        Check(changed == 1 && ri.data.mouse.lLastX == 0 && ri.data.mouse.lLastY == 0 && ri.data.mouse.usButtonFlags == 0 &&
                ri.data.mouse.usButtonData == 0 && ri.header.dwSize == sizeof(RAWINPUT),
            "GetRawInputData path: mouse deltas, buttons and wheel zeroed for the game, record size kept");
        Frame(2);
        Check(io.MouseDown[0], "...and the left button reached ImGui from the raw record");
        ri.data.mouse.usButtonFlags = RI_MOUSE_LEFT_BUTTON_UP;
        menu::test::FilterRawInput(&ri, 1, false);
        Frame(2);
        Check(!io.MouseDown[0], "...button up too");
        // GetRawInputBuffer layout: keyboard record + mouse record back to back.
        alignas(8) BYTE buffer[2 * sizeof(RAWINPUT)]{};
        auto* r0 = reinterpret_cast<RAWINPUT*>(buffer);
        r0->header.dwType = RIM_TYPEKEYBOARD;
        r0->header.dwSize = sizeof(RAWINPUT);
        r0->data.keyboard.VKey = 'W';
        auto* r1 = NEXTRAWINPUTBLOCK(r0);
        r1->header.dwType = RIM_TYPEMOUSE;
        r1->header.dwSize = sizeof(RAWINPUT);
        r1->data.mouse.lLastX = 5;
        r1->data.mouse.lLastY = 6;
        Check(menu::test::FilterRawInput(buffer, 2, true) == 1 && r1->data.mouse.lLastX == 0 && r1->data.mouse.lLastY == 0 &&
                r0->data.keyboard.VKey == 'W',
            "GetRawInputBuffer path: the mouse record is zeroed, the keyboard record untouched");

        menu::SetOpen(false);
        Frame(4);
        Check(!menu::IsOpen(), "closed again");
        // Input stays blocked until every key is up (at most 1.5 s), so the closing key never reaches the game.
        long dummy[2];
        for (int i = 0; i < 40 && menu::test::FrozenCursor(dummy); ++i)
        {
            Frame();
            Sleep(50);
        }
        Check(!menu::test::FrozenCursor(dummy), "input released after closing");
        PostMessageW(g_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(30, 30));
        got = PeekMessageW(&m, g_hwnd, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_REMOVE);
        Check(got && m.message == WM_MOUSEMOVE, "after closing the game's loop gets WM_MOUSEMOVE again");
        RAWINPUT after{};
        after.header.dwType = RIM_TYPEMOUSE;
        after.data.mouse.lLastX = 9;
        Check(menu::test::FilterRawInput(&after, 1, false) == 0 && after.data.mouse.lLastX == 9, "after closing raw input passes untouched");
        menu::test::TreatAllCallersAsGame(false);
    }

    // --- per-map profiles ------------------------------------------------------------------------------------------
    {
        const fs::path mapsDir = g_scratch / "dsr_maps";
        auto profileValue = [&](const char* map, const wchar_t* id) {
            return Ini(menu::test::ProfilePath(map), L"Settings", id);
        };
        int files = 0;
        for (const auto& e : fs::directory_iterator(mapsDir, ec))
            files += e.path().extension() == ".ini" ? 1 : 0;
        Check(files == 17 && Ini(menuIni, L"Profiles", L"Seeded") == "1",
            "first start seeded 17 map profiles (dsr_maps\\) and wrote [Profiles] Seeded=1, got " + std::to_string(files));
        // Seeded from the settings as they were at the first Configure (= the original inis).
        const fs::path origRc = g_scratch / "original_rc.tmp", origVol = g_scratch / "original_vol.tmp";
        {
            std::ofstream o(origRc, std::ios::binary);
            o << original.at("dsr_rc.ini");
            std::ofstream v(origVol, std::ios::binary);
            v << original.at("dsr_vol.ini");
        }
        Check(profileValue("m10_01", L"vol.SunIntensity") == Ini(origVol, L"Vol", L"SunIntensity") &&
                profileValue("m10_01", L"rcm.OcclusionStrength") == Ini(origRc, L"RCMerge", L"OcclusionStrength") &&
                profileValue("m10_01", L"rcm.OcclusionStrength") != Ini(g_scratch / "dsr_rc.ini", L"RCMerge", L"OcclusionStrength"),
            "seeded m10_01: SunIntensity = the ini's; OcclusionStrength = the original (the category reset came later)");
        Check(profileValue("m10_01", L"core.ForceVsync") == "<absent>" && profileValue("m10_01", L"sssr.ActiveKey") == "<absent>" &&
                profileValue("m10_01", L"vol.GridZ") == "<absent>" && profileValue("m10_01", L"ao.Power") != "<absent>",
            "profiles hold live settings only (no startup-only keys, no hotkeys)");

        // Entering a map writes its saved values back: dsr_rc.ini returns to the original bytes.
        snap = Snapshot();
        menu::SetCurrentMap("m10_01");
        menu::test::ApplyDetectedMapNow();
        Check(menu::test::ActiveMap() == "m10_01" && menu::test::SelectedMap() == "m10_01", "SetCurrentMap(m10_01) -> active + selected");
        Check(ReadBytes(g_scratch / "dsr_rc.ini") == original.at("dsr_rc.ini"),
            "entering m10_01 restored its saved OcclusionStrength / BounceGain (dsr_rc.ini byte-identical to the original)");
        // Same map again (bonfire rest, death): nothing is written.
        snap = Snapshot();
        menu::SetCurrentMap("m10_01");
        menu::test::ApplyDetectedMapNow();
        OnlyChanged(snap, {}, "same map again writes nothing");
        menu::SetCurrentMap("m99_99");
        menu::test::ApplyDetectedMapNow();
        Check(menu::test::ActiveMap() == "m10_01", "unknown map id ignored");

        // Edit + Save in the menu.
        menu::SetOpen(true);
        Frame(3);
        Click("cat.Atmosphere");
        Check(!menu::test::ProfileModified(), "no unsaved marker right after loading");
        Drag("set.vol.SunIntensity", 0.5f, 0.8f);
        const std::string edited = V("vol.SunIntensity");
        Check(edited != profileValue("m10_01", L"vol.SunIntensity") && menu::test::ProfileModified(),
            "an edit (SunIntensity " + edited + ") marks the map unsaved");
        Screenshot(g_scratch / "menu_map_unsaved.png");
        Click("map.save");
        Frame(2);
        Check(profileValue("m10_01", L"vol.SunIntensity") == edited && !menu::test::ProfileModified(),
            "Save writes it to dsr_maps\\m10_01.ini and clears the marker");

        // Another map: its own values; back: the saved edit.
        menu::SetCurrentMap("m10_02");
        Frame(2);
        Check(menu::test::ActiveMap() == "m10_02" && V("vol.SunIntensity") == profileValue("m10_02", L"vol.SunIntensity") &&
                V("vol.SunIntensity") != edited,
            "entering m10_02 loads its SunIntensity " + V("vol.SunIntensity"));
        menu::SetCurrentMap("m10_01");
        Frame(2);
        Check(V("vol.SunIntensity") == edited && Ini(volIni, L"Vol", L"SunIntensity") == edited,
            "back in m10_01: the saved " + edited + " is in dsr_vol.ini again");

        // Dropdown: pick a map with a profile -> loaded now (the detected map stays m10_01).
        Click("map");
        Frame(2);
        Screenshot(g_scratch / "menu_map_dropdown.png");
        Click("mapopt.m10_02");
        Frame(2);
        Check(menu::test::SelectedMap() == "m10_02" && menu::test::ActiveMap() == "m10_01" &&
                V("vol.SunIntensity") == profileValue("m10_02", L"vol.SunIntensity"),
            "picking m10_02 in the dropdown loads its settings, the detected map stays m10_01");

        // Dropdown: a map without a profile -> prompt -> current settings become its template.
        fs::remove(menu::test::ProfilePath("m15_01"), ec);
        menu::SetOpen(false);
        Frame(2);
        menu::SetOpen(true); // reopening drops the profile cache (the file was deleted by hand)
        Frame(3);
        snap = Snapshot();
        Click("map");
        Frame(2);
        Click("mapopt.m15_01");
        Frame(3);
        float pr[4];
        Check(menu::test::ItemRect("map.create", pr) && !fs::exists(menu::test::ProfilePath("m15_01")),
            "picking a map with no profile asks first (nothing written yet)");
        Screenshot(g_scratch / "menu_map_create.png");
        Click("map.create");
        Frame(2);
        Check(fs::exists(menu::test::ProfilePath("m15_01")) && menu::test::SelectedMap() == "m15_01" &&
                profileValue("m15_01", L"vol.SunIntensity") == V("vol.SunIntensity"),
            "'Use current settings' creates dsr_maps\\m15_01.ini from the live values and selects it");
        OnlyChanged(snap, {}, "creating a profile writes no feature ini");

        // Save to all maps: asks first; Cancel writes nothing; confirm writes the live values to every map.
        Click("cat.Atmosphere");
        Drag("set.vol.SunIntensity", 0.5f, 0.3f);
        const std::string allValue = V("vol.SunIntensity");
        auto mapsWith = [&](const std::string& v) {
            int n = 0;
            for (const maps::MapInfo& m : maps::kMaps)
                n += profileValue(m.key, L"vol.SunIntensity") == v ? 1 : 0;
            return n;
        };
        Check(allValue != edited && mapsWith(allValue) == 0, "a new SunIntensity (" + allValue + ") is in no profile yet");
        Click("map.saveall");
        Frame(2);
        Check(menu::test::ItemRect("map.saveall.confirm", pr) && mapsWith(allValue) == 0, "'Save to all maps' asks first");
        Screenshot(g_scratch / "menu_map_saveall.png");
        Click("map.saveall.cancel");
        Frame(2);
        Check(mapsWith(allValue) == 0, "Cancel writes no profile");
        snap = Snapshot();
        Click("map.saveall");
        Frame(2);
        Click("map.saveall.confirm");
        Frame(2);
        Check(mapsWith(allValue) == maps::kMapCount && !menu::test::ProfileModified(),
            "confirm saves the live value to all " + std::to_string(maps::kMapCount) + " maps, nothing unsaved");
        OnlyChanged(snap, {}, "'Save to all maps' writes no feature ini");
        menu::SetOpen(false);
        Frame(2);

        // Restart: Seeded=1 keeps existing (edited) profiles; [Profiles] Enabled=0 turns map changes off.
        menu::Shutdown();
        menu::Configure(g_scratch, &Log);
        Check(profileValue("m10_01", L"vol.SunIntensity") == allValue, "a restart does not re-seed over saved profiles");
        menu::Shutdown();
        WritePrivateProfileStringW(L"Profiles", L"Enabled", L"0", menuIni.c_str());
        menu::Configure(g_scratch, &Log);
        snap = Snapshot();
        menu::SetCurrentMap("m10_02");
        menu::test::ApplyDetectedMapNow();
        OnlyChanged(snap, {}, "[Profiles] Enabled=0: a map change writes nothing");
        WritePrivateProfileStringW(L"Profiles", L"Enabled", L"1", menuIni.c_str());
    }

    // --- empty catalog -------------------------------------------------------------------------------------------
    menu::Shutdown();
    const menu::test::Catalog empty{ nullptr, 0, nullptr, 0, nullptr, 0 };
    menu::test::OverrideCatalog(&empty);
    menu::Configure(g_scratch, &Log);
    menu::SetOpen(true);
    Frame(4);
    Check(menu::IsOpen(), "empty catalog: opens and draws without crashing");
    Screenshot(g_scratch / "menu_empty_catalog.png");
    menu::SetOpen(false);
    Frame(2);
    menu::Shutdown();
    menu::test::OverrideCatalog(nullptr);

    // --- Enabled=0 -----------------------------------------------------------------------------------------------
    WritePrivateProfileStringW(L"Menu", L"Enabled", L"0", menuIni.c_str());
    snap = Snapshot();
    menu::Configure(g_scratch, &Log);
    menu::SetOpen(true);
    Frame(4);
    Check(!menu::test::Enabled() && !menu::IsOpen(), "[Menu] Enabled=0: menu stays off");
    OnlyChanged(snap, {}, "Enabled=0 writes nothing");
    menu::Shutdown();

    // --- the game root was only read -------------------------------------------------------------------------------
    bool untouched = true;
    std::string changedNames;
    for (const auto& [name, bytes] : gameFiles)
        if (ReadBytes(gameRoot / name) != bytes)
        {
            untouched = false;
            changedNames += " " + name;
        }
    // The harness only writes under the scratch folder; a difference here means something else (e.g. the running
    // game's menu) edited the game-root ini during the run.
    Check(untouched && fs::exists(gameRoot / "dsr_menu.ini") == hadMenuIni,
        "game-root inis untouched, no dsr_menu.ini created there" + (changedNames.empty() ? "" : " -- changed during the run:" + changedNames));

    std::cout << "\n" << g_pass << " passed, " << g_fail << " failed\n";
    g_logFile << g_pass << " passed, " << g_fail << " failed\n";
    DestroyWindow(g_hwnd);
    return g_fail == 0 ? 0 : 1;
}
