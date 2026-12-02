// Live sun direction offset (ShadowBank rows in memory). See include/sun_dir.h.

#include "sun_dir.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <vector>

namespace sundir
{
namespace
{
constexpr char kType[] = "SHADOW_BANK";  // 11 chars + NUL, at blob +0xC
constexpr uint32_t kRowSize = 0x2C;      // ShadowBank row: 6 x s16 + 8 x f32
constexpr size_t kMaxHits = 256;

std::filesystem::path g_root;
LogFn g_log = nullptr;

void Log(const std::string& s)
{
    if (g_log)
        g_log("[sundir] " + s);
}

struct Blob
{
    uintptr_t base = 0;
    uint16_t rows = 0;
    std::vector<uint32_t> id, dataOff;
    std::vector<int16_t> origX, origY, wroteX, wroteY;
};
std::vector<Blob> g_blobs; // worker thread only

bool Readable(DWORD protect)
{
    if (protect & (PAGE_GUARD | PAGE_NOACCESS))
        return false;
    return (protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)) != 0;
}

// Raw search of one region for the type string; no C++ objects here (SEH).
size_t ScanRegion(const char* p, size_t n, uintptr_t* hits, size_t count, size_t max)
{
    __try
    {
        const char* end = p + n;
        const char* q = p;
        while (count < max && q + sizeof(kType) <= end)
        {
            q = static_cast<const char*>(std::memchr(q, 'S', static_cast<size_t>(end - q) - (sizeof(kType) - 1)));
            if (!q)
                break;
            if (std::memcmp(q, kType, sizeof(kType)) == 0 && reinterpret_cast<uintptr_t>(q) >= 0xC + 0x10000)
                hits[count++] = reinterpret_cast<uintptr_t>(q) - 0xC;
            ++q;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return count;
}

bool SafeRead(uintptr_t a, void* out, size_t n)
{
    __try
    {
        std::memcpy(out, reinterpret_cast<const void*>(a), n);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool SafeWrite16(uintptr_t a, int16_t v)
{
    __try
    {
        *reinterpret_cast<volatile int16_t*>(a) = v;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// Header check: strings offset @0, data offset @4, row count @0xA; rows packed after a 12-byte-per-row table.
bool Validate(uintptr_t base, Blob& b)
{
    uint8_t h[0x30];
    if (!SafeRead(base, h, sizeof(h)) || std::memcmp(h + 0xC, kType, sizeof(kType)) != 0)
        return false;
    uint32_t strOff, dataOff;
    uint16_t rows;
    std::memcpy(&strOff, h + 0, 4);
    std::memcpy(&dataOff, h + 4, 4);
    std::memcpy(&rows, h + 0xA, 2);
    if (rows == 0 || rows > 4096 || dataOff != 0x30u + 12u * rows || strOff != dataOff + kRowSize * rows)
        return false;
    std::vector<uint8_t> table(12u * rows);
    if (!SafeRead(base + 0x30, table.data(), table.size()))
        return false;
    b.base = base;
    b.rows = rows;
    b.id.resize(rows);
    b.dataOff.resize(rows);
    for (uint32_t i = 0; i < rows; ++i)
    {
        std::memcpy(&b.id[i], &table[12u * i], 4);
        std::memcpy(&b.dataOff[i], &table[12u * i + 4], 4);
        if (b.dataOff[i] < dataOff || b.dataOff[i] + kRowSize > strOff)
            return false;
    }
    return true;
}

bool ReadXY(const Blob& b, uint32_t i, int16_t& x, int16_t& y)
{
    int16_t v[2];
    if (!SafeRead(b.base + b.dataOff[i], v, sizeof(v)))
        return false;
    x = v[0];
    y = v[1];
    return true;
}

bool Capture(Blob& b)
{
    b.origX.assign(b.rows, 0);
    b.origY.assign(b.rows, 0);
    for (uint32_t i = 0; i < b.rows; ++i)
        if (!ReadXY(b, i, b.origX[i], b.origY[i]))
            return false;
    b.wroteX = b.origX;
    b.wroteY = b.origY;
    return true;
}

int16_t TargetX(int16_t o, int pitch) { return static_cast<int16_t>(std::clamp(o + pitch, -89, 89)); }
int16_t TargetY(int16_t o, int yaw)
{
    int v = (o + yaw) % 360;
    if (v >= 180)
        v -= 360;
    if (v < -180)
        v += 360;
    return static_cast<int16_t>(v);
}

// Writes the targets. false = the blob is gone or was reloaded (its values are no longer the ones we wrote).
bool Apply(Blob& b, int pitch, int yaw)
{
    Blob check;
    if (!Validate(b.base, check) || check.rows != b.rows || check.dataOff != b.dataOff)
        return false;
    for (uint32_t i = 0; i < b.rows; ++i)
    {
        int16_t x, y;
        if (!ReadXY(b, i, x, y))
            return false;
        if (x != b.wroteX[i] || y != b.wroteY[i])
            return false; // reloaded: the caller recaptures
    }
    for (uint32_t i = 0; i < b.rows; ++i)
    {
        const int16_t x = (pitch || yaw) ? TargetX(b.origX[i], pitch) : b.origX[i];
        const int16_t y = (pitch || yaw) ? TargetY(b.origY[i], yaw) : b.origY[i];
        if (x != b.wroteX[i] && SafeWrite16(b.base + b.dataOff[i], x))
            b.wroteX[i] = x;
        if (y != b.wroteY[i] && SafeWrite16(b.base + b.dataOff[i] + 2, y))
            b.wroteY[i] = y;
    }
    return true;
}

void FullScan(int pitch, int yaw)
{
    std::vector<uintptr_t> hits(kMaxHits);
    size_t count = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    uintptr_t a = 0x10000;
    const uint64_t t0 = GetTickCount64();
    while (a < 0x7FFFFFFF0000ull && count < kMaxHits && VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof(mbi)))
    {
        const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && Readable(mbi.Protect))
            count = ScanRegion(static_cast<const char*>(mbi.BaseAddress), mbi.RegionSize, hits.data(), count, kMaxHits);
        if (next <= a)
            break;
        a = next;
    }
    std::vector<Blob> found;
    for (size_t i = 0; i < count; ++i)
    {
        auto known = std::find_if(g_blobs.begin(), g_blobs.end(), [&](const Blob& b) { return b.base == hits[i]; });
        if (known != g_blobs.end())
        {
            if (Apply(*known, pitch, yaw))
            {
                found.push_back(std::move(*known));
                continue;
            }
        }
        Blob b;
        if (Validate(hits[i], b) && Capture(b) && Apply(b, pitch, yaw))
            found.push_back(std::move(b));
    }
    g_blobs = std::move(found);
    std::ostringstream t;
    t << "scan " << (GetTickCount64() - t0) << " ms: " << g_blobs.size() << " ShadowBank table(s) (" << count
      << " string hits), offset pitch " << pitch << " yaw " << yaw;
    int shown = 0;
    for (const Blob& b : g_blobs)
        for (uint32_t i = 0; i < b.rows && shown < 24; ++i)
            if (b.origX[i] || b.origY[i])
            {
                t << (shown++ ? ", " : "; rows ") << b.id[i] << ": " << b.origX[i] << "/" << b.origY[i];
                if (pitch || yaw)
                    t << " -> " << b.wroteX[i] << "/" << b.wroteY[i];
            }
    Log(t.str());
}

DWORD WINAPI Worker(void*)
{
    const std::wstring ini = (g_root / "dsr_shadow.ini").wstring();
    int lastPitch = 0, lastYaw = 0;
    bool first = true;
    uint64_t lastScan = 0;
    for (;;)
    {
        const int pitch = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"SunDir", L"PitchOffset", 0, ini.c_str())), -180, 180);
        const int yaw = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"SunDir", L"YawOffset", 0, ini.c_str())), -360, 360);
        const bool active = pitch || yaw;
        const bool changed = first ? active : (pitch != lastPitch || yaw != lastYaw);
        const uint64_t now = GetTickCount64();
        if (changed || (active && now - lastScan > 10000))
        {
            FullScan(pitch, yaw);
            lastScan = now;
            if (!active)
                g_blobs.clear(); // originals written back
        }
        else if (active)
        {
            for (auto it = g_blobs.begin(); it != g_blobs.end();)
            {
                if (Apply(*it, pitch, yaw))
                    ++it;
                else if (Validate(it->base, *it) && Capture(*it) && Apply(*it, pitch, yaw))
                    ++it; // reloaded table: new originals
                else
                    it = g_blobs.erase(it);
            }
        }
        first = false;
        lastPitch = pitch;
        lastYaw = yaw;
        Sleep(500);
    }
}
} // namespace

void Configure(const std::filesystem::path& root, LogFn log)
{
    g_root = root;
    g_log = log;
    if (HANDLE h = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr))
        CloseHandle(h);
}
} // namespace sundir
