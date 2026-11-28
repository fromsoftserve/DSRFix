#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

// GPU frame profiler (2026-11-22). Inert unless dsr_prof.ini [Prof] Enabled=1 (re-read about every 2 s, so switch it
// on at the spot you want to measure). While on, it samples a window of Frames consecutive frames every Every frames:
//   - a segment starts at every render-target bind (OMSetRenderTargets hooks) and at our own passes (Scope);
//   - each segment gets a GPU timestamp and a pipeline-statistics query (draws, primitives, PS invocations);
//   - after the window, all timestamps are sorted by GPU time (deferred command lists execute later than they are
//     recorded), so each interval belongs to the segment whose stamp opened it;
//   - one "[prof]" report: ms per frame per label (targets or our pass), draws, primitives, PS invocations, overdraw
//     (PS invocations / target pixels), plus idle (Present / vsync wait) and the game's occlusion-query use.
// Per-draw replays (point-light cubes, RC voxel, sun two-sided) are not segmented (Suppress); they count toward the
// shadow pass they ride on. Get their own cost by toggling them (F4, Shift+F4, [RCTrace] Replay) between reports.
//   [Prof]
//   Enabled=0      ; 1 = sample windows
//   Frames=32      ; frames per window
//   Every=600      ; frames from one window start to the next
//   Top=40         ; labels in the report
//   Stats=1        ; 0 = timestamps only (no pipeline-statistics queries)
//   Cpu=1          ; CPU-side timers ("[prof] cpu" lines): frame period, time blocked in Present, time inside
//                  ; ExecuteCommandList, per-draw hook time, per-cascade recording spans. Counted both inside the GPU
//                  ; window and between windows (the GPU window itself adds a lock and a state read per draw)
//   ReplayScopes=0 ; bit 0: each RC voxel caster replay gets its own segment ("ours: rc voxel replay"), bit 1: each
//                  ; sun back-face replay ("ours: sun back-face replay"). Adds two queries per replay: measuring only
//
// Reading the wait rows (2026-11-22): a segment only knows what was bound, not whether the GPU was working. Time
// the GPU spends WAITING for the CPU lands in whatever segment was open on the immediate context:
//   "(between lists: ...)"  from the end of one ExecuteCommandList to the start of the next (immediate context);
//   "... [imm]"             target binds made on the immediate context itself (the game unbinds there between lists);
//   "(list start: ...)"     a command list's commands before its first target bind;
//   "(idle: ...)"           after Present.
// Rows without [imm] are inside command lists: the GPU (or the driver replaying the list) is working there.
namespace prof
{
using LogFn = void (*)(const std::string&);

void Configure(const std::filesystem::path& root, LogFn log);
// Device CreateQuery/CreatePredicate and context Begin/SetPredication counters (the game's occlusion-query use).
bool HookDevice(ID3D11Device* device, ID3D11DeviceContext* immediate);
void HookContext(ID3D11DeviceContext* context);

// After the game's (filtered) OMSetRenderTargets(AndUAVs) call: starts a segment labelled by the bound targets.
void OnTargets(ID3D11DeviceContext* context, UINT count, ID3D11RenderTargetView* const* rtvs,
    ID3D11DepthStencilView* dsv, UINT uavCount);
// Before a draw or dispatch: counts it; opens a segment if none is open (after a list boundary or a Scope).
void OnWork(ID3D11DeviceContext* context, bool draw);
// Before EVERY FinishCommandList (hook and the TAA split): a query must not span two command lists.
void OnFinish(ID3D11DeviceContext* context);
// Before ExecuteCommandList on the immediate context.
void OnExecute(ID3D11DeviceContext* context);
// After ExecuteCommandList returned (immediate context): what follows until the next list is the render thread's
// own time; the GPU waits there when the next list is not recorded yet.
void OnExecuted(ID3D11DeviceContext* context);
// Present (immediate context), before the real Present.
void OnPresent(ID3D11DeviceContext* immediate);
// Right after the real Present returned (CPU timers: time blocked in Present).
void OnPresented();

// ---- CPU-side timers ([Prof] Cpu=1; all of them are one relaxed atomic load when the profiler is off) ----
enum class Cpu : int
{
    DrawHook,       // whole draw hook (game draw call to return), all draws
    DrawHookShadow, // the same, draws with the sun shadow atlas bound
    DrawD3D,        // inside the original D3D draw calls (the game's draw and our replays' draws)
    SkippedDraw,    // count: game draws not issued as such (far-cascade cache reuse, or replaced by the fused draw)
    BackFace,       // sun back-face replay (state changes + its draw)
    Fused,          // sun two-sided fused draw (state changes + the one draw)
    RcReplay,       // RC voxel caster replay (state changes + its draw)
    Pcube,          // point-light cube replay
    MapHook,        // Map hook, the original Map excluded
    UnmapHook,      // Unmap hook, the original Unmap excluded
    UpdateHook,     // UpdateSubresource hook, the original excluded
    Execute,        // inside ExecuteCommandList (immediate context)
    Count
};
bool CpuOn();
// [FrameTime]: keep the CPU counters on while recording (whatever [Prof] says); per-frame totals since the last call
// (arrays of Cpu::Count); is a GPU profiling window open (it perturbs the frames it covers).
void ForceCpu(bool on);
void TakeFrame(int64_t* ticks, uint64_t* n);
bool WindowActive();
int64_t CpuNow(); // QueryPerformanceCounter ticks
void CpuAdd(Cpu what, int64_t ticks, uint32_t count = 1);
// A shadow-atlas draw of `cascade` on this context: recording span (first to last draw of a cascade run) and count.
void CpuCascadeDraw(ID3D11DeviceContext* context, unsigned cascade);
class CpuTimer
{
public:
    explicit CpuTimer(Cpu what) : m_what(what), m_start(CpuOn() ? CpuNow() : 0) {}
    ~CpuTimer() { if (m_start) CpuAdd(m_what, CpuNow() - m_start); }
    CpuTimer(const CpuTimer&) = delete;
    CpuTimer& operator=(const CpuTimer&) = delete;
    // Time spent in the callee is not this timer's (e.g. the original D3D call inside a hook).
    void Exclude(int64_t ticks) { if (m_start) m_start += ticks; }
    bool On() const { return m_start != 0; }
private:
    Cpu m_what;
    int64_t m_start;
};
// Draw hook bracket: Begin at entry, End at exit (adds DrawHook or DrawHookShadow, by whether CpuCascadeDraw ran).
int64_t CpuDrawBegin();
void CpuDrawEnd(int64_t begin);

// Our own pass: one segment with this label, render-target binds inside it do not segment.
class Scope
{
public:
    Scope(ID3D11DeviceContext* context, const char* label);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    ID3D11DeviceContext* m_context;
    bool m_on;
};

// One replay inside a Suppress block as its own segment ([Prof] ReplayScopes bit `bit`); the segment that was open
// (the shadow pass) is reopened afterwards so the game's own draw is not billed to the replay.
class ReplayScope
{
public:
    ReplayScope(ID3D11DeviceContext* context, const char* label, unsigned bit);
    ~ReplayScope();
    ReplayScope(const ReplayScope&) = delete;
    ReplayScope& operator=(const ReplayScope&) = delete;
private:
    ID3D11DeviceContext* m_context;
    int m_previous;
    bool m_on;
};

// Render-target binds inside do not segment (per-draw replays that bind their own target and restore the game's).
class Suppress
{
public:
    explicit Suppress(ID3D11DeviceContext* context);
    ~Suppress();
    Suppress(const Suppress&) = delete;
    Suppress& operator=(const Suppress&) = delete;
private:
    ID3D11DeviceContext* m_context;
    bool m_on;
};
}
