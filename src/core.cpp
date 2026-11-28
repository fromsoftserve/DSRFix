#include "proxy_api.h"
#include "d3d11_state.h"
#include "shadow_scale.h"
#include "light_recon.h"
#include "point_shadow.h"
#include "ao_probe.h"
#include "ao.h"
#include "sssr.h"
#include "rc.h"
#include "rc_merge.h"
#include "vol.h"
#include "pcss.h"
#include "prof.h"
#include "constant_capture.h"
#include "sun_cache.h"
#include "tonemap.h"
#include "playerlit.h"
#include "dbgvars.h"
#include "gloss.h"
#include "skin.h"
#include "wet.h"
#include "dof.h"
#include "reflect.h"
#include "menu.h" // [menu] in-game settings menu
#include "map_detect.h" // [maps] current map for the per-map profiles
#include "bonfire.h" // [Bonfire] PTDE bonfire effects (file redirect)
#include "foliage.h" // [Foliage] per-piece wind sway (Developer -> Foliage mode)
#include "taa.h" // [TAA] new resolve at the game's TAA draw (docs/taa-contract.md); CAS is in cas.cpp

#include <dxgi1_2.h>
#include <MinHook.h>
#include <sl.h>
#include <sl_dlss.h>
#include <sl_security.h>

#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
using Microsoft::WRL::ComPtr;
using DirectX::XMMATRIX;
using DirectX::XMFLOAT4X4;

constexpr std::array<uint8_t, 16> kTaaHash = {
    0x65, 0xec, 0xec, 0xa0, 0xd3, 0x71, 0xbd, 0xf7,
    0x9b, 0x3e, 0x0b, 0xe5, 0x32, 0x73, 0x67, 0x61
};
constexpr uint32_t kViewportId = 0;
constexpr size_t kRequiredConstantBytes = 1264;

struct StreamlineApi
{
    HMODULE module{};
    PFun_slInit* init{};
    PFun_slIsFeatureSupported* isFeatureSupported{};
    PFun_slGetFeatureRequirements* getFeatureRequirements{};
    PFun_slSetD3DDevice* setD3DDevice{};
    PFun_slGetNewFrameToken* getNewFrameToken{};
    PFun_slSetConstants* setConstants{};
    PFun_slSetTagForFrame* setTagForFrame{};
    PFun_slEvaluateFeature* evaluateFeature{};
    PFun_slGetFeatureFunction* getFeatureFunction{};
    PFun_slUpgradeInterface* upgradeInterface{};
    PFun_slDLSSSetOptions* dlssSetOptions{};
    PFun_slDLSSGetOptimalSettings* dlssGetOptimalSettings{};
};

std::recursive_mutex g_initMutex;
std::mutex g_logMutex;
std::mutex g_shaderMutex;
std::mutex g_contextMutex;
std::unordered_map<ID3D11PixelShader*, std::array<uint8_t, 16>> g_shaderHashes;
std::unordered_set<ID3D11PixelShader*> g_loggedShaderBindings;
std::filesystem::path g_root;
StreamlineApi g_sl;
bool g_initAttempted = false;
bool g_streamlineReady = false;
bool g_streamlineSkipped = false; // [dlaa-optional] [DLAA] Enabled=0 at launch: Streamline is never loaded
bool g_deviceReady = false;
ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11DeviceContext> g_context;
ComPtr<ID3D11PixelShader> g_taaShader;
ComPtr<ID3D11Texture2D> g_dlaaOutput;
ComPtr<ID3D11Buffer> g_constantStaging;
std::vector<std::byte> g_constantBytes;
UINT g_outputWidth = 0;
UINT g_outputHeight = 0;
UINT g_loggedTaaFrames = 0;
uint64_t g_evaluatedFrames = 0;
bool g_resetDlaa = true;
bool g_hasPreviousCamera = false;
XMFLOAT4X4 g_previousClipToWorld{};
std::array<float, 3> g_previousCameraPosition{};
std::atomic_bool g_dlaaEnabled = true;
// [DLAA] EffectsWithoutDlaa: with DLAA off (F9 or [DLAA] Enabled=0) the game's own TAA runs and RC / SSSR / fog
// still run at the TAA point (before the game's TAA draw). 0 = DLAA off also switches those off (old F9 behaviour).
std::atomic_bool g_effectsWithoutDlaa = true;
std::atomic_bool g_jitterEnabled = true;
std::atomic<float> g_jitterX = 0.0f;
std::atomic<float> g_jitterY = 0.0f;
std::array<std::atomic<float>, 3> g_sceneCameraPosition{};
std::atomic_uint32_t g_projectionJitterUpdates = 0;
std::atomic_uint32_t g_jitterPhase = 0;
std::atomic<float> g_sceneNear = 0.0f;
std::atomic_uint32_t g_projectionRejects = 0;
std::atomic_uint32_t g_projectionRepatches = 0;
std::atomic_uint32_t g_projectionNoOverwrite = 0;
thread_local bool g_taaBound = false;
thread_local bool g_inTaaDraw = false;
// Size the subpixel jitter is computed for: the TAA target (set at every TAA draw, DLAA or not). 0 = no TAA seen yet.
std::atomic_uint32_t g_jitterWidth = 0;
std::atomic_uint32_t g_jitterHeight = 0;
// Jitter goes into the scene: DLAA on, or the new TAA resolve ([TAA] Mode=1). The game's own TAA stays unjittered.
bool JitterActive()
{
    return g_jitterEnabled.load() && (g_dlaaEnabled.load() || taa::WantsJitter()) && g_jitterWidth.load() != 0;
}

// dsr_dlaa.ini [DLAA]
float g_jitterSignX = 1.0f;
float g_jitterSignY = 1.0f;
std::atomic_bool g_splitCommandLists = true;
std::atomic_bool g_fullMotionVectors = true;
bool g_upgradeSwapchain = true;
bool g_forceVsync = true;
// Highest D3D11 feature level added in front of the game's own request: 0 = the game's list unchanged,
// 1 = 11_1, 2 = 12_0, 3 = 12_1 (the highest a D3D11 device can have; 12_2 exists only in D3D12).
int g_maxFeatureLevel = 3;
// When the jitter advances: 0 = TAA draw recorded, 1 = Present, 2 = TAA executed on the immediate context.
enum JitterBoundary : int { kBoundaryTaaRecord = 0, kBoundaryPresent = 1, kBoundaryTaaExecute = 2 };
std::atomic_int g_jitterBoundary = kBoundaryTaaExecute;
const char* BoundaryName()
{
    switch (g_jitterBoundary.load())
    {
    case kBoundaryTaaRecord: return "TAA record";
    case kBoundaryPresent: return "Present";
    default: return "TAA execute";
    }
}

// Full-screen motion vector pass (game motion buffer only carries object motion;
// static pixels hold an "invalid" marker that the game's TAA replaces with depth reprojection).
ComPtr<ID3D11ComputeShader> g_mvecShader;
ComPtr<ID3D11Buffer> g_mvecConstants;
ComPtr<ID3D11Texture2D> g_mvecTexture;
ComPtr<ID3D11UnorderedAccessView> g_mvecUav;
bool g_mvecFailed = false;

// Jitter that was baked into the scene buffers of one recorded frame.
struct FrameJitter
{
    float x = 0.0f;
    float y = 0.0f;
    bool applied = false;
    uint32_t patches = 0;
    uint32_t rejects = 0;
    uint32_t epoch = 0;
};

// Per recording thread: what happened on a deferred context after its TAA draw was recorded.
struct RecordingState
{
    ID3D11DeviceContext* context = nullptr;
    uint32_t drawsAfterTaa = 0;
    bool split = false;
    std::unordered_set<ID3D11Resource*> discardedSinceSplit;
};
thread_local RecordingState t_recording;

float Halton(uint32_t index, uint32_t base);

using CreatePixelShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T,
    ID3D11ClassLinkage*, ID3D11PixelShader**);
using CreateDeferredContextFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, UINT, ID3D11DeviceContext**);
using PSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11PixelShader*,
    ID3D11ClassInstance* const*, UINT);
using VSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11VertexShader*,
    ID3D11ClassInstance* const*, UINT);
using DrawFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using DrawIndexedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using DrawInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
using DrawIndexedInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT, INT);
using DrawAutoFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*);
using DrawIndexedInstancedIndirectFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
using DrawInstancedIndirectFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
using ExecuteCommandListFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11CommandList*, BOOL);
using FinishCommandListFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, BOOL, ID3D11CommandList**);
using MapFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT,
    D3D11_MAPPED_SUBRESOURCE*);
using UnmapFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT);
using UpdateSubresourceFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT,
    const D3D11_BOX*, const void*, UINT, UINT);
struct ContextOriginals
{
    PSSetShaderFn psSetShader{};
    VSSetShaderFn vsSetShader{};
    DrawFn draw{};
    DrawIndexedFn drawIndexed{};
    DrawInstancedFn drawInstanced{};
    DrawIndexedInstancedFn drawIndexedInstanced{};
    DrawAutoFn drawAuto{};
    DrawIndexedInstancedIndirectFn drawIndexedInstancedIndirect{};
    DrawInstancedIndirectFn drawInstancedIndirect{};
    ExecuteCommandListFn executeCommandList{};
    FinishCommandListFn finishCommandList{};
    MapFn map{};
    UnmapFn unmap{};
    UpdateSubresourceFn updateSubresource{};
};
struct TaaCapture
{
    ComPtr<ID3D11ShaderResourceView> color;
    ComPtr<ID3D11ShaderResourceView> depth;
    ComPtr<ID3D11ShaderResourceView> motion;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11RenderTargetView> target;
    std::vector<std::byte> constantData;
    ComPtr<ID3D11CommandList> preList; // everything recorded up to and including the TAA draw (native: before it)
    bool native = false; // recorded with DLAA off and effects on: preList ends before the game's TAA draw
    taa::Plan taaPlan; // [TAA] what our resolve / CAS does at this draw (empty = the game's TAA as is)
    FrameJitter jitter;
    uint64_t seq = 0; // recording order (exact next-frame eye: oldest unexecuted capture = next frame)
};
std::atomic_uint64_t g_taaSeq = 0;
struct MappedConstant
{
    void* data;
    UINT size;
    D3D11_MAP type;
};
struct ContextHookRecord
{
    void* target;
    void* detour;
    void* original;
};
CreatePixelShaderFn g_originalCreatePixelShader = nullptr;
CreateDeferredContextFn g_originalCreateDeferredContext = nullptr;
std::unordered_map<void*, ContextOriginals> g_contextOriginals;
std::atomic_uint32_t g_contextOriginalsGeneration = 1; // bumped (under g_contextMutex) whenever the map changes
std::vector<ContextHookRecord> g_contextHookRecords;
std::mutex g_taaCaptureMutex;
std::unordered_map<ID3D11DeviceContext*, std::vector<TaaCapture>> g_recordingTaa;
std::unordered_map<ID3D11CommandList*, std::vector<TaaCapture>> g_commandListTaa;
// CPU copies of the last write to each constant buffer (ConstantSnapshot) and the pointers between Map and Unmap:
// include/constant_capture.h (sharded since 2026-11-22; one mutex here used to serialise every recording thread).
ccap::Store g_constantStore;

// The resource as a buffer, nullptr for textures. Asked on every Map: QueryInterface (two interlocked operations and
// an interface search) is replaced by GetType and a cast. D3D11's buffer object has one interface chain
// (ID3D11Buffer : ID3D11Resource), so the cast is the pointer QueryInterface returns; that is checked on the first
// buffers seen, and if it ever differs this falls back to QueryInterface for good (the copies are keyed by the
// ID3D11Buffer pointer the modules get from VSGetConstantBuffers).
void Log(const std::string& message);
ID3D11Buffer* BufferOf(ID3D11Resource* resource)
{
    static std::atomic<int> checked{ 0 };
    static std::atomic<bool> castDiffers{ false };
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
        return nullptr;
    ID3D11Buffer* const cast = static_cast<ID3D11Buffer*>(resource);
    if (checked.load(std::memory_order_relaxed) >= 256 && !castDiffers.load(std::memory_order_relaxed))
        return cast;
    ComPtr<ID3D11Buffer> queried;
    if (FAILED(resource->QueryInterface(IID_PPV_ARGS(&queried))))
        return nullptr;
    checked.fetch_add(1, std::memory_order_relaxed);
    if (queried.Get() != cast && !castDiffers.exchange(true))
        Log("ID3D11Buffer pointer differs from its ID3D11Resource pointer: constant capture keeps QueryInterface.");
    return queried.Get(); // the device holds the buffer while it is mapped / being updated
}

void Log(const std::string& message)
{
    std::lock_guard lock(g_logMutex);
    std::ofstream log(g_root / "dsr_dlaa.log", std::ios::app);
    log << message << '\n';
}

std::string HashString(const std::array<uint8_t, 16>& hash)
{
    std::ostringstream text;
    text << std::hex << std::setfill('0');
    for (const uint8_t value : hash)
        text << std::setw(2) << static_cast<uint32_t>(value);
    return text.str();
}

std::filesystem::path ModuleDirectory()
{
    wchar_t path[MAX_PATH]{};
    HMODULE self{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ModuleDirectory), &self);
    GetModuleFileNameW(self, path, MAX_PATH);
    return std::filesystem::path(path).parent_path();
}

std::filesystem::path SystemModule(const wchar_t* name)
{
    wchar_t path[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    return std::filesystem::path(path) / name;
}

bool LoadFunction(HMODULE module, const char* name, auto& destination)
{
    destination = reinterpret_cast<std::remove_reference_t<decltype(destination)>>(GetProcAddress(module, name));
    if (!destination)
        Log(std::string("Missing Streamline export: ") + name);
    return destination != nullptr;
}

void LoadConfig()
{
    const auto ini = (g_root / "dsr_dlaa.ini").wstring();
    if (!std::filesystem::exists(ini))
    {
        std::ofstream out(g_root / "dsr_dlaa.ini");
        out << "[DLAA]\n"
               "; Flip the sign of the subpixel jitter reported to DLSS. Set one to 1 if edges shimmer or the image\n"
               "; looks softer/doubled with jitter on (F10) than with jitter off.\n"
               "JitterFlipX=0\n"
               "JitterFlipY=0\n"
               "; 1 = subpixel camera jitter for the new TAA ([TAA] Mode=1) and for DLAA. F10 toggles it in game.\n"
               "Jitter=1\n"
               "; 1 = split the game's post-process command list at the TAA draw, so the mod's effects and the new\n"
               ";     TAA run before it (and DLAA, when on, is inserted before bloom/tonemap/UI read the result).\n"
               "; 0 = debug only: effects / DLAA are applied after the whole command list ran.\n"
               "SplitCommandList=1\n"
               "; 1 = build full motion vectors (object motion + depth reprojection) for DLSS and the SSSR\n"
               ";     denoiser, on frames where one of them uses them.\n"
               "; 0 = pass the game's raw object-only motion buffer (debug).\n"
               "FullMotionVectors=1\n"
               "; 1 = route the game's swapchain through Streamline's present proxy (original behaviour).\n"
               "; 0 = leave presentation untouched (try this if you see screen tearing).\n"
               "UpgradeSwapchain=1\n"
               "; When the subpixel jitter advances: 2 = right after the frame's TAA executes (default),\n"
               "; 1 = at Present, 0 = when the TAA draw is recorded (old). F6 cycles 0/1/2 in game.\n"
               "JitterBoundary=2\n"
               "; 1 = present with vsync (the game requests none, which tears once DLAA adds frame time).\n"
               "ForceVsync=1\n"
               "; Highest D3D11 feature level requested for the game's device, above the game's own 11_0:\n"
               "; 0 = the game's request unchanged, 1 = 11_1, 2 = 12_0, 3 = 12_1 (default). Falls back to the\n"
               "; game's request if device creation fails. Read once at startup.\n"
               "MaxFeatureLevel=3\n"
               "; Optional NVIDIA DLAA. 1 = load Streamline and start with DLAA on (F9 switches it in game);\n"
               "; 0 = Streamline is not loaded and DLAA costs nothing (restart after changing this).\n"
               "Enabled=1\n"
               "; With DLAA off: 1 = GI, AO, SSSR and fog run (before the TAA); 0 = they are off too (old F9).\n"
               "EffectsWithoutDlaa=1\n";
    }
    g_jitterSignX = GetPrivateProfileIntW(L"DLAA", L"JitterFlipX", 0, ini.c_str()) != 0 ? -1.0f : 1.0f;
    g_jitterSignY = GetPrivateProfileIntW(L"DLAA", L"JitterFlipY", 0, ini.c_str()) != 0 ? -1.0f : 1.0f;
    g_splitCommandLists = GetPrivateProfileIntW(L"DLAA", L"SplitCommandList", 1, ini.c_str()) != 0;
    g_fullMotionVectors = GetPrivateProfileIntW(L"DLAA", L"FullMotionVectors", 1, ini.c_str()) != 0;
    g_jitterEnabled = GetPrivateProfileIntW(L"DLAA", L"Jitter", 1, ini.c_str()) != 0;
    g_upgradeSwapchain = GetPrivateProfileIntW(L"DLAA", L"UpgradeSwapchain", 1, ini.c_str()) != 0;
    g_jitterBoundary = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"DLAA", L"JitterBoundary", 2, ini.c_str())), 0, 2);
    g_forceVsync = GetPrivateProfileIntW(L"DLAA", L"ForceVsync", 1, ini.c_str()) != 0;
    g_dlaaEnabled = GetPrivateProfileIntW(L"DLAA", L"Enabled", 1, ini.c_str()) != 0;
    g_effectsWithoutDlaa = GetPrivateProfileIntW(L"DLAA", L"EffectsWithoutDlaa", 1, ini.c_str()) != 0;
    g_maxFeatureLevel = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"DLAA", L"MaxFeatureLevel", 3, ini.c_str())), 0, 3);
    std::ostringstream text;
    text << "Config: JitterSign " << g_jitterSignX << ',' << g_jitterSignY << ", SplitCommandList "
         << g_splitCommandLists.load() << ", FullMotionVectors " << g_fullMotionVectors.load() << ", Jitter "
         << g_jitterEnabled.load() << ", UpgradeSwapchain " << g_upgradeSwapchain << ", JitterBoundary "
         << BoundaryName() << ", ForceVsync " << g_forceVsync << ", MaxFeatureLevel " << g_maxFeatureLevel << ", Enabled (DLAA at start) "
         << g_dlaaEnabled.load() << ", EffectsWithoutDlaa " << g_effectsWithoutDlaa.load();
    Log(text.str());
}

bool EnsureStreamline()
{
    std::lock_guard lock(g_initMutex);
    if (g_initAttempted)
        return g_streamlineReady;
    g_initAttempted = true;
    g_root = ModuleDirectory();
    LoadConfig();
    // before anything else: the game has not loaded its common effects yet
    bonfire::Install(g_root, &Log);

    // [dlaa-optional] DLAA off at launch: do not load or initialise Streamline at all (the same path as a GPU
    // without DLSS). slInit has to run before the device/swapchain exist, so DLAA needs Enabled=1 and a restart.
    if (!g_dlaaEnabled.load())
    {
        g_streamlineSkipped = true;
        Log("DLAA is off ([DLAA] Enabled=0): Streamline not loaded. Set Enabled=1 and restart the game to use DLAA.");
        return false;
    }

    const auto interposer = g_root / "sl.interposer.dll";
    if (!std::filesystem::exists(interposer))
    {
        Log("DLAA disabled: sl.interposer.dll is missing; using the original renderer.");
        return false;
    }
    if (!sl::security::verifyEmbeddedSignature(interposer.c_str()))
    {
        Log("DLAA disabled: NVIDIA signature verification failed for sl.interposer.dll.");
        return false;
    }

    g_sl.module = LoadLibraryW(interposer.c_str());
    if (!g_sl.module)
    {
        Log("DLAA disabled: LoadLibrary failed for sl.interposer.dll.");
        return false;
    }

    bool loaded = true;
    loaded &= LoadFunction(g_sl.module, "slInit", g_sl.init);
    loaded &= LoadFunction(g_sl.module, "slIsFeatureSupported", g_sl.isFeatureSupported);
    loaded &= LoadFunction(g_sl.module, "slGetFeatureRequirements", g_sl.getFeatureRequirements);
    loaded &= LoadFunction(g_sl.module, "slSetD3DDevice", g_sl.setD3DDevice);
    loaded &= LoadFunction(g_sl.module, "slGetNewFrameToken", g_sl.getNewFrameToken);
    loaded &= LoadFunction(g_sl.module, "slSetConstants", g_sl.setConstants);
    loaded &= LoadFunction(g_sl.module, "slSetTagForFrame", g_sl.setTagForFrame);
    loaded &= LoadFunction(g_sl.module, "slEvaluateFeature", g_sl.evaluateFeature);
    loaded &= LoadFunction(g_sl.module, "slGetFeatureFunction", g_sl.getFeatureFunction);
    loaded &= LoadFunction(g_sl.module, "slUpgradeInterface", g_sl.upgradeInterface);
    if (!loaded)
        return false;

    const sl::Feature features[] = { sl::kFeatureDLSS };
    const wchar_t* pluginPaths[] = { g_root.c_str() };
    sl::Preferences preferences{};
    preferences.featuresToLoad = features;
    preferences.numFeaturesToLoad = 1;
    preferences.engine = sl::EngineType::eCustom;
    preferences.engineVersion = "Dark Souls Remastered 1.0";
    preferences.projectId = "e4b7db30-981f-4a44-9f10-cf3b2b5475a1";
    preferences.renderAPI = sl::RenderAPI::eD3D11;
    preferences.flags = sl::PreferenceFlags::eUseFrameBasedResourceTagging |
        sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking;
    preferences.pathsToPlugins = pluginPaths;
    preferences.numPathsToPlugins = 1;
    preferences.pathToLogsAndData = g_root.c_str();
    preferences.logLevel = sl::LogLevel::eVerbose;

    const sl::Result result = g_sl.init(preferences, sl::kSDKVersion);
    if (result != sl::Result::eOk)
    {
        Log("slInit failed with result " + std::to_string(static_cast<int>(result)) +
            "; using the original renderer.");
        return false;
    }
    g_streamlineReady = true;
    Log("Streamline initialized for native-resolution DLAA. F9 toggles DLAA.");
    return true;
}

HMODULE LoadSystemLibrary(const wchar_t* name)
{
    const auto path = SystemModule(name);
    return path.empty() ? nullptr : LoadLibraryW(path.c_str());
}

bool CheckResult(sl::Result result, const char* operation)
{
    if (result == sl::Result::eOk)
        return true;
    Log(std::string(operation) + " failed with result " + std::to_string(static_cast<int>(result)) +
        "; original TAA will be used for this draw.");
    return false;
}

bool HookFunction(void* target, void* detour, void** original, const char* name)
{
    const MH_STATUS created = MH_CreateHook(target, detour, original);
    if (created != MH_OK && created != MH_ERROR_ALREADY_CREATED)
    {
        Log(std::string("MH_CreateHook failed for ") + name + ": " + MH_StatusToString(created));
        return false;
    }
    const MH_STATUS enabled = MH_EnableHook(target);
    if (enabled != MH_OK && enabled != MH_ERROR_ENABLED)
    {
        Log(std::string("MH_EnableHook failed for ") + name + ": " + MH_StatusToString(enabled));
        return false;
    }
    return true;
}

// Every hooked call comes through here (a draw with one constant write: three times). The table only changes when
// a new kind of context is hooked, so each thread keeps the entries it last used and takes g_contextMutex only when
// the table changed since (2026-11-22: the lock was shared by all recording threads on every call).
const ContextOriginals& OriginalContextFunctions(ID3D11DeviceContext* context)
{
    void* vtable = *reinterpret_cast<void***>(context);
    struct Cached
    {
        void* vtable = nullptr;
        uint32_t generation = 0;
        ContextOriginals originals;
    };
    thread_local Cached cache[2]; // immediate + deferred vtables
    thread_local unsigned next = 0;
    const uint32_t generation = g_contextOriginalsGeneration.load(std::memory_order_acquire);
    for (Cached& c : cache)
        if (c.vtable == vtable && c.generation == generation)
            return c.originals;
    static const ContextOriginals none{};
    std::lock_guard lock(g_contextMutex);
    const auto found = g_contextOriginals.find(vtable);
    if (found == g_contextOriginals.end())
        return none;
    Cached& c = cache[next++ & 1u];
    c.vtable = vtable;
    c.generation = g_contextOriginalsGeneration.load(std::memory_order_relaxed);
    c.originals = found->second;
    return c.originals;
}

HRESULT STDMETHODCALLTYPE CreatePixelShaderHook(ID3D11Device* device, const void* bytecode,
    SIZE_T bytecodeLength, ID3D11ClassLinkage* linkage, ID3D11PixelShader** shader)
{
    const HRESULT result = g_originalCreatePixelShader(device, bytecode, bytecodeLength, linkage, shader);
    if (SUCCEEDED(result) && shader && *shader && bytecode && bytecodeLength >= 20 && device == g_device.Get())
    {
        std::array<uint8_t, 16> hash{};
        std::memcpy(hash.data(), static_cast<const uint8_t*>(bytecode) + 4, hash.size());
        {
            std::lock_guard lock(g_shaderMutex);
            g_shaderHashes[*shader] = hash;
        }
        vol::OnCreatePixelShader(*shader, bytecode, bytecodeLength);
        gloss::OnCreatePixelShader(*shader, bytecode, bytecodeLength); // [Gloss] patched programs read PS b4
        skin::OnCreatePixelShader(*shader, bytecode, bytecodeLength); // [Skin] skin-patched Subsurf programs read PS b5
        wet::OnCreatePixelShader(*shader, bytecode, bytecodeLength); // [Wetness] wet-patched programs read PS b6
        if (hash == kTaaHash)
        {
            g_taaShader = *shader;
            Log("Matched DSR FRPG_Fil_ResolveTAA pixel shader.");
        }
    }
    return result;
}

void STDMETHODCALLTYPE VSSetShaderHook(ID3D11DeviceContext* context, ID3D11VertexShader* shader,
    ID3D11ClassInstance* const* instances, UINT instanceCount)
{
    OriginalContextFunctions(context).vsSetShader(context, shader, instances, instanceCount);
    foliage::OnVSSetShader(context, shader); // [Foliage] patched wind VS bound on this context?
}

void STDMETHODCALLTYPE PSSetShaderHook(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
    ID3D11ClassInstance* const* instances, UINT instanceCount)
{
    static bool anyLogged = false;
    if (!anyLogged) { Log("PSSetShader hook is active."); anyLogged = true; }
    OriginalContextFunctions(context).psSetShader(context, shader, instances, instanceCount);
    gloss::OnPSSetShader(context, shader); // binds PS b4 (metal gloss) for gloss-patched programs
    skin::OnPSSetShader(context, shader); // binds PS b5 (skin SSS) for skin-patched programs
    wet::OnPSSetShader(context, shader); // binds PS b6 (scene wetness) for wet-patched programs
    bool isTaa = false;
    std::array<uint8_t, 16> boundHash{};
    bool haveHash = false;
    if (shader)
    {
        std::lock_guard lock(g_shaderMutex);
        const auto found = g_shaderHashes.find(shader);
        if (found != g_shaderHashes.end())
        {
            isTaa = found->second == kTaaHash;
            boundHash = found->second;
            haveHash = true;
            if (g_loggedShaderBindings.insert(shader).second)
                Log("Pixel shader bound: " + HashString(found->second));
        }
    }
    aoprobe::OnPSSetShader(context, haveHash ? &boundHash : nullptr);
    tonemap::OnPSSetShader(context, haveHash ? &boundHash : nullptr);
    dof::OnPSSetShader(context, haveHash ? &boundHash : nullptr);
    reflect::OnPSSetShader(context, haveHash ? &boundHash : nullptr);
    if (isTaa)
    {
        static bool logged = false;
        if (!logged)
        {
            std::ostringstream text;
            text << "TAA shader bound on context " << context << "; main context " << g_context.Get();
            Log(text.str());
            logged = true;
        }
    }
    if (context == g_context.Get())
        g_taaBound = isTaa;
}

bool GetTexture2D(ID3D11ShaderResourceView* view, ComPtr<ID3D11Texture2D>& texture,
    D3D11_TEXTURE2D_DESC& desc)
{
    if (!view)
        return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
    view->GetDesc(&viewDesc);
    if (viewDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || viewDesc.Texture2D.MostDetailedMip != 0)
        return false;
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    if (FAILED(resource.As(&texture)) || !texture)
        return false;
    texture->GetDesc(&desc);
    return desc.SampleDesc.Count == 1 && desc.MipLevels >= 1 && desc.ArraySize >= 1;
}

bool GetTargetTexture(ID3D11RenderTargetView* view, ComPtr<ID3D11Texture2D>& texture,
    D3D11_TEXTURE2D_DESC& desc)
{
    if (!view)
        return false;
    D3D11_RENDER_TARGET_VIEW_DESC viewDesc{};
    view->GetDesc(&viewDesc);
    if (viewDesc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D)
        return false;
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    if (FAILED(resource.As(&texture)) || !texture)
        return false;
    texture->GetDesc(&desc);
    return desc.SampleDesc.Count == 1 && desc.MipLevels == 1 && desc.ArraySize == 1;
}

bool ReadConstants(ID3D11DeviceContext* context, ID3D11Buffer* constantBuffer)
{
    if (!constantBuffer)
        return false;
    D3D11_BUFFER_DESC desc{};
    constantBuffer->GetDesc(&desc);
    if (desc.ByteWidth < kRequiredConstantBytes)
        return false;
    if (!g_constantStaging || g_constantBytes.size() != desc.ByteWidth)
    {
        D3D11_BUFFER_DESC stagingDesc = desc;
        stagingDesc.Usage = D3D11_USAGE_STAGING;
        stagingDesc.BindFlags = 0;
        stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        stagingDesc.MiscFlags = 0;
        stagingDesc.StructureByteStride = 0;
        g_constantStaging.Reset();
        if (FAILED(g_device->CreateBuffer(&stagingDesc, nullptr, &g_constantStaging)))
            return false;
        g_constantBytes.resize(desc.ByteWidth);
    }

    context->CopyResource(g_constantStaging.Get(), constantBuffer);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(g_constantStaging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;
    std::memcpy(g_constantBytes.data(), mapped.pData, g_constantBytes.size());
    context->Unmap(g_constantStaging.Get(), 0);
    return true;
}

template<typename T>
T ConstantAt(size_t offset)
{
    T value{};
    std::memcpy(&value, g_constantBytes.data() + offset, sizeof(T));
    return value;
}

bool Finite(const XMMATRIX& matrix)
{
    XMFLOAT4X4 values;
    XMStoreFloat4x4(&values, matrix);
    return std::all_of(&values.m[0][0], &values.m[0][0] + 16,
        [](float value) { return std::isfinite(value); });
}

sl::float4x4 ToStreamline(const XMMATRIX& matrix)
{
    sl::float4x4 result{};
    XMFLOAT4X4 values;
    XMStoreFloat4x4(&values, matrix);
    std::memcpy(&result, &values, sizeof(result));
    return result;
}

void LogRawConstants()
{
    static bool logged = false;
    if (logged)
        return;
    logged = true;
    for (const size_t offset : { size_t{0}, size_t{64}, size_t{928}, size_t{1184} })
    {
        const auto values = ConstantAt<XMFLOAT4X4>(offset);
        std::ostringstream text;
        text << "Raw TAA constants at " << offset << ":" << std::setprecision(9);
        for (const auto& row : values.m)
            for (const float value : row)
                text << ' ' << value;
        Log(text.str());
    }
    for (const size_t offset : { size_t{128}, size_t{1248} })
    {
        const auto values = ConstantAt<std::array<float, 4>>(offset);
        std::ostringstream text;
        text << "Raw TAA constants at " << offset << ":" << std::setprecision(9);
        for (const float value : values)
            text << ' ' << value;
        Log(text.str());
    }
}

sssr::ffx::Camera g_sssrCamera{};  // set by BuildConstants for the SSSR passes
std::atomic<float> g_aoProjection[4]{};  // m00, m11, m22, m32 of g_sssrCamera, read by the AO passes' recording threads
std::atomic<bool> g_aoProjectionValid{ false };

bool AoProjection(float out[4])
{
    if (!g_aoProjectionValid.load())
        return false;
    for (int i = 0; i < 4; ++i)
        out[i] = g_aoProjection[i].load();
    return true;
}

bool BuildConstants(sl::Constants& constants, const FrameJitter& jitter, XMMATRIX& clipToPrevClipOut)
{
    LogRawConstants();
    const auto storedInverse = ConstantAt<XMFLOAT4X4>(928);
    const auto cameraParameters = ConstantAt<std::array<float, 4>>(128);
    const auto cameraPosition = ConstantAt<std::array<float, 4>>(1248);
    const XMMATRIX clipToWorld = XMMatrixTranspose(XMLoadFloat4x4(&storedInverse));
    if (!Finite(clipToWorld) || !std::all_of(cameraPosition.begin(), cameraPosition.end(),
            [](float value) { return std::isfinite(value); }))
        return false;

    XMFLOAT4X4 inverseValues;
    XMStoreFloat4x4(&inverseValues, clipToWorld);
    const float horizontalScale = DirectX::XMVectorGetX(DirectX::XMVector3Length(
        DirectX::XMVectorSet(inverseValues.m[0][0], inverseValues.m[0][1], inverseValues.m[0][2], 0.0f)));
    const float verticalScale = DirectX::XMVectorGetX(DirectX::XMVector3Length(
        DirectX::XMVectorSet(inverseValues.m[1][0], inverseValues.m[1][1], inverseValues.m[1][2], 0.0f)));
    const float nearPlane = cameraParameters[0];
    const float farPlane = cameraParameters[1];
    if (!(horizontalScale > 0.0f) || !(verticalScale > 0.0f) || !(nearPlane > 0.0f) || !(farPlane > nearPlane) ||
        !std::isfinite(nearPlane) || !std::isfinite(farPlane))
        return false;

    const float m00 = 1.0f / horizontalScale;
    const float m11 = 1.0f / verticalScale;
    const float m22 = farPlane / (farPlane - nearPlane);
    const float m32 = -nearPlane * m22;
    const XMMATRIX projection = DirectX::XMMatrixSet(
        m00, 0.0f, 0.0f, 0.0f,
        0.0f, m11, 0.0f, 0.0f,
        0.0f, 0.0f, m22, 1.0f,
        0.0f, 0.0f, m32, 0.0f);
    DirectX::XMVECTOR determinant;
    const XMMATRIX inverseProjection = XMMatrixInverse(&determinant, projection);
    const XMMATRIX currentViewClip = XMMatrixInverse(&determinant, clipToWorld);
    if (!Finite(projection) || !Finite(inverseProjection) || !Finite(currentViewClip) ||
        !std::isfinite(DirectX::XMVectorGetX(determinant)) || DirectX::XMVectorGetX(determinant) == 0.0f)
        return false;
    const XMMATRIX viewToWorld = projection * clipToWorld;

    const bool useCurrentAsPrevious = g_resetDlaa || !g_hasPreviousCamera;
    const XMMATRIX previousClipToWorld = useCurrentAsPrevious ? clipToWorld : XMLoadFloat4x4(&g_previousClipToWorld);
    const XMMATRIX previousViewClip = useCurrentAsPrevious
        ? currentViewClip : XMMatrixInverse(&determinant, previousClipToWorld);
    const std::array<float, 3> previousPosition = useCurrentAsPrevious
        ? std::array<float, 3>{ cameraPosition[0], cameraPosition[1], cameraPosition[2] }
        : g_previousCameraPosition;
    const XMMATRIX cameraDelta = DirectX::XMMatrixTranslation(cameraPosition[0] - previousPosition[0],
        cameraPosition[1] - previousPosition[1], cameraPosition[2] - previousPosition[2]);
    const XMMATRIX clipToPreviousClip = clipToWorld * cameraDelta * previousViewClip;
    const XMMATRIX previousClipToClip = XMMatrixInverse(&determinant, clipToPreviousClip);
    if (!Finite(viewToWorld) || !Finite(clipToPreviousClip) || !Finite(previousClipToClip) ||
        !std::isfinite(DirectX::XMVectorGetX(determinant)) || DirectX::XMVectorGetX(determinant) == 0.0f)
        return false;

    XMFLOAT4X4 camera;
    XMStoreFloat4x4(&camera, viewToWorld);
    constants.cameraViewToClip = ToStreamline(projection);
    constants.clipToCameraView = ToStreamline(inverseProjection);
    constants.clipToLensClip = ToStreamline(DirectX::XMMatrixIdentity());
    constants.clipToPrevClip = ToStreamline(clipToPreviousClip);
    constants.prevClipToClip = ToStreamline(previousClipToClip);
    clipToPrevClipOut = clipToPreviousClip;
    constants.jitterOffset = jitter.applied
        ? sl::float2{ g_jitterSignX * jitter.x, g_jitterSignY * jitter.y } : sl::float2{ 0.0f, 0.0f };
    // Overridden by EvaluateDlaa when the full motion vector pass runs.
    constants.mvecScale = { -1.0f, 1.0f };
    constants.cameraPinholeOffset = { 0.0f, 0.0f };
    constants.cameraPos = { cameraPosition[0], cameraPosition[1], cameraPosition[2] };
    constants.cameraRight = { camera.m[0][0], camera.m[0][1], camera.m[0][2] };
    constants.cameraUp = { camera.m[1][0], camera.m[1][1], camera.m[1][2] };
    constants.cameraFwd = { camera.m[2][0], camera.m[2][1], camera.m[2][2] };
    constants.cameraNear = nearPlane;
    constants.cameraFar = farPlane;
    constants.cameraFOV = 2.0f * std::atan(1.0f / m11);
    constants.cameraAspectRatio = m11 / m00;
    constants.motionVectorsInvalidValue = 1.0f;
    constants.depthInverted = sl::Boolean::eFalse;
    constants.cameraMotionIncluded = sl::Boolean::eFalse;
    constants.motionVectors3D = sl::Boolean::eFalse;
    constants.reset = g_resetDlaa ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    constants.orthographicProjection = sl::Boolean::eFalse;
    constants.motionVectorsDilated = sl::Boolean::eFalse;
    constants.motionVectorsJittered = sl::Boolean::eFalse;

    XMStoreFloat4x4(&g_previousClipToWorld, clipToWorld);
    XMStoreFloat4x4(&g_sssrCamera.clipToWorld, clipToWorld);
    XMStoreFloat4x4(&g_sssrCamera.projection, projection);
    g_aoProjection[0] = g_sssrCamera.projection.m[0][0];
    g_aoProjection[1] = g_sssrCamera.projection.m[1][1];
    g_aoProjection[2] = g_sssrCamera.projection.m[2][2];
    g_aoProjection[3] = g_sssrCamera.projection.m[3][2];
    g_aoProjectionValid = true;
    XMStoreFloat4x4(&g_sssrCamera.clipToPrevClip, clipToPreviousClip);
    g_sssrCamera.position = { cameraPosition[0], cameraPosition[1], cameraPosition[2] };
    // The rendered offset (see the projection patch): not the DLSS-reported sign, which JitterFlip may invert.
    g_sssrCamera.jitterPx = jitter.applied ? DirectX::XMFLOAT2{ jitter.x, jitter.y } : DirectX::XMFLOAT2{ 0.0f, 0.0f };
    g_previousCameraPosition = { cameraPosition[0], cameraPosition[1], cameraPosition[2] };
    for (size_t i = 0; i < g_sceneCameraPosition.size(); ++i)
        g_sceneCameraPosition[i] = cameraPosition[i];
    g_sceneNear = nearPlane;
    g_hasPreviousCamera = true;
    return true;
}

bool EnsureOutput(const D3D11_TEXTURE2D_DESC& targetDesc)
{
    if (g_dlaaOutput && g_outputWidth == targetDesc.Width && g_outputHeight == targetDesc.Height)
        return true;

    g_dlaaOutput.Reset();
    D3D11_TEXTURE2D_DESC desc = targetDesc;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    desc.CPUAccessFlags = 0;
    desc.MiscFlags = 0;
    if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_dlaaOutput)))
    {
        Log("Could not create the DLAA output texture; original TAA will be used.");
        return false;
    }
    g_outputWidth = desc.Width;
    g_outputHeight = desc.Height;
    g_resetDlaa = true;
    return true;
}

// Mirrors FRPG_Fil_ResolveTAA: t3.x < 1 means a per-object vector (curr - prev in UV, Y flipped);
// otherwise the pixel is reprojected from depth with the camera matrices. Output is DLSS
// convention: UV-space offset from the current pixel to its previous-frame position.
constexpr char kMvecShader[] = R"(
cbuffer C : register(b0)
{
    row_major float4x4 ClipToPrevClip;
    float4 Size; // width, height, 1/width, 1/height
};
Texture2D<float> Depth : register(t0);
Texture2D<float2> Motion : register(t1);
RWTexture2D<float2> Output : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)Size.x || id.y >= (uint)Size.y)
        return;
    float2 uv = (float2(id.xy) + 0.5) * Size.zw;
    float2 m = Motion.Load(int3(id.xy, 0));
    float2 mv;
    if (m.x < 1.0)
    {
        mv = float2(-m.x, m.y);
    }
    else
    {
        float d = Depth.Load(int3(id.xy, 0));
        float4 prev = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0), ClipToPrevClip);
        float2 prevUv = prev.xy / prev.w * float2(0.5, -0.5) + 0.5;
        mv = (abs(prev.w) > 1e-6) ? prevUv - uv : float2(0.0, 0.0);
    }
    Output[id.xy] = mv;
}
)";

bool EnsureMvecPass(UINT width, UINT height)
{
    if (g_mvecFailed)
        return false;
    if (!g_mvecShader)
    {
        ComPtr<ID3DBlob> code;
        ComPtr<ID3DBlob> errors;
        if (FAILED(D3DCompile(kMvecShader, sizeof(kMvecShader) - 1, "dsr_dlaa_mvec", nullptr, nullptr, "main",
                "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) ||
            FAILED(g_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                &g_mvecShader)))
        {
            Log(std::string("Motion vector shader failed to build; using the raw motion buffer. ") +
                (errors ? static_cast<const char*>(errors->GetBufferPointer()) : ""));
            g_mvecFailed = true;
            return false;
        }
        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth = 80;
        cbDesc.Usage = D3D11_USAGE_DEFAULT;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(g_device->CreateBuffer(&cbDesc, nullptr, &g_mvecConstants)))
        {
            g_mvecFailed = true;
            return false;
        }
        Log("Full motion vector pass ready.");
    }
    if (g_mvecTexture)
    {
        D3D11_TEXTURE2D_DESC desc{};
        g_mvecTexture->GetDesc(&desc);
        if (desc.Width == width && desc.Height == height)
            return true;
        g_mvecUav.Reset();
        g_mvecTexture.Reset();
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &g_mvecTexture)) ||
        FAILED(g_device->CreateUnorderedAccessView(g_mvecTexture.Get(), nullptr, &g_mvecUav)))
    {
        Log("Could not allocate the motion vector texture; using the raw motion buffer.");
        g_mvecTexture.Reset();
        g_mvecUav.Reset();
        g_mvecFailed = true;
        return false;
    }
    return true;
}

// Caller owns state save/restore (D3D11State covers CS shader, SRVs, CBs and UAVs).
bool RunMvecPass(ID3D11DeviceContext* context, ID3D11ShaderResourceView* depth, ID3D11ShaderResourceView* motion,
    UINT width, UINT height, const XMMATRIX& clipToPrevClip)
{
    if (!g_fullMotionVectors || !EnsureMvecPass(width, height))
        return false;
    struct
    {
        XMFLOAT4X4 clipToPrevClip;
        float size[4];
    } data{};
    XMStoreFloat4x4(&data.clipToPrevClip, clipToPrevClip);
    data.size[0] = static_cast<float>(width);
    data.size[1] = static_cast<float>(height);
    data.size[2] = 1.0f / static_cast<float>(width);
    data.size[3] = 1.0f / static_cast<float>(height);
    context->UpdateSubresource(g_mvecConstants.Get(), 0, nullptr, &data, 0, 0);

    // Unbind the inputs from the pixel stage so the UAV write is not hazard-nulled.
    ID3D11ShaderResourceView* nullViews[4]{};
    ID3D11RenderTargetView* nullTargets[1]{};
    context->PSSetShaderResources(0, 4, nullViews);
    context->OMSetRenderTargets(1, nullTargets, nullptr);

    ID3D11ShaderResourceView* views[] = { depth, motion };
    ID3D11Buffer* buffers[] = { g_mvecConstants.Get() };
    ID3D11UnorderedAccessView* uavs[] = { g_mvecUav.Get() };
    context->CSSetShader(g_mvecShader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 2, views);
    context->CSSetConstantBuffers(0, 1, buffers);
    context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    context->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    ID3D11UnorderedAccessView* nullUav[1]{};
    ID3D11ShaderResourceView* nullCs[2]{};
    context->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
    context->CSSetShaderResources(0, 2, nullCs);
    context->CSSetShader(nullptr, nullptr, 0);
    return true;
}

void LogTaaInputs(const D3D11_TEXTURE2D_DESC& color, const D3D11_TEXTURE2D_DESC& depth,
    const D3D11_TEXTURE2D_DESC& motion, const sl::Constants& constants)
{
    if (g_loggedTaaFrames >= 5)
        return;
    ++g_loggedTaaFrames;
    std::ostringstream text;
    text << "TAA frame " << g_loggedTaaFrames << ": color=" << color.Width << 'x' << color.Height
        << " format=" << color.Format << ", depth=" << depth.Width << 'x' << depth.Height
        << " format=" << depth.Format << ", motion=" << motion.Width << 'x' << motion.Height
        << " format=" << motion.Format << ", near/far=" << constants.cameraNear << '/'
        << constants.cameraFar << ", fov/aspect=" << constants.cameraFOV << '/'
        << constants.cameraAspectRatio << ", projection m00/m11/m02/m12="
        << constants.cameraViewToClip[0].x << '/' << constants.cameraViewToClip[1].y << '/'
        << constants.cameraViewToClip[0].z << '/' << constants.cameraViewToClip[1].z;
    Log(text.str());
}

// runDlaa false (native TAA mode): only the camera constants, the motion-vector pass and the effects (RC, SSSR,
// fog) run; the game's own TAA draw follows and nothing is copied to its target.
bool EvaluateDlaa(ID3D11DeviceContext* context, const std::vector<std::byte>* recordedConstants,
    const FrameJitter& jitter, bool runDlaa = true, bool runEffects = true)
{
    // [TAA] runEffects false (native mode only, EffectsWithoutDlaa=0 with the new TAA or CAS on): the camera
    // constants still run (the jitter matcher needs the scene near plane and eye), RC / SSSR / fog do not.
    runEffects = runEffects || runDlaa;
    if (!g_streamlineReady)
        runDlaa = false; // no Streamline: never DLSS (g_dlaaEnabled is forced off at device init as well)
    ComPtr<ID3D11ShaderResourceView> colorView;
    ComPtr<ID3D11ShaderResourceView> depthView;
    ComPtr<ID3D11ShaderResourceView> motionView;
    ComPtr<ID3D11Buffer> constantBuffer;
    ComPtr<ID3D11RenderTargetView> targetView;
    context->PSGetShaderResources(0, 1, &colorView);
    context->PSGetShaderResources(2, 1, &depthView);
    context->PSGetShaderResources(3, 1, &motionView);
    context->PSGetConstantBuffers(0, 1, &constantBuffer);
    context->OMGetRenderTargets(1, &targetView, nullptr);

    ComPtr<ID3D11Texture2D> color;
    ComPtr<ID3D11Texture2D> depth;
    ComPtr<ID3D11Texture2D> motion;
    ComPtr<ID3D11Texture2D> target;
    D3D11_TEXTURE2D_DESC colorDesc{};
    D3D11_TEXTURE2D_DESC depthDesc{};
    D3D11_TEXTURE2D_DESC motionDesc{};
    D3D11_TEXTURE2D_DESC targetDesc{};
    if (!GetTexture2D(colorView.Get(), color, colorDesc) ||
        !GetTexture2D(depthView.Get(), depth, depthDesc) ||
        !GetTexture2D(motionView.Get(), motion, motionDesc) ||
        !GetTargetTexture(targetView.Get(), target, targetDesc))
    {
        static bool logged = false;
        if (!logged) { Log("TAA input capture rejected a missing or non-2D resource."); logged = true; }
        return false;
    }
    if (colorDesc.Width != targetDesc.Width || colorDesc.Height != targetDesc.Height ||
        depthDesc.Width != targetDesc.Width || depthDesc.Height != targetDesc.Height ||
        motionDesc.Width != targetDesc.Width || motionDesc.Height != targetDesc.Height ||
        colorDesc.Format != targetDesc.Format)
    {
        static bool logged = false;
        if (!logged)
        {
            std::ostringstream text;
            text << "TAA resource mismatch: color " << colorDesc.Width << 'x' << colorDesc.Height
                << " fmt " << colorDesc.Format << ", depth " << depthDesc.Width << 'x' << depthDesc.Height
                << ", motion " << motionDesc.Width << 'x' << motionDesc.Height << ", target "
                << targetDesc.Width << 'x' << targetDesc.Height << " fmt " << targetDesc.Format;
            Log(text.str());
            logged = true;
        }
        return false;
    }
    if (runDlaa && !EnsureOutput(targetDesc))
    {
        Log("TAA output allocation failed; original TAA will be used.");
        return false;
    }
    if (recordedConstants && recordedConstants->size() >= kRequiredConstantBytes)
    {
        g_constantBytes = *recordedConstants;
        static bool logged = false;
        if (!logged) { Log("Using the TAA recording-time constant snapshot."); logged = true; }
    }
    else if (!ReadConstants(context, constantBuffer.Get()))
    {
        static bool logged = false;
        if (!logged) { Log("TAA constant readback failed and no recording-time snapshot is available."); logged = true; }
        return false;
    }

    sl::Constants constants{};
    XMMATRIX clipToPrevClip = DirectX::XMMatrixIdentity();
    if (!BuildConstants(constants, jitter, clipToPrevClip))
    {
        static bool logged = false;
        if (!logged) { Log("TAA camera constants were incomplete or singular."); logged = true; }
        return false;
    }
    LogTaaInputs(colorDesc, depthDesc, motionDesc, constants);

    if (!runEffects)
    {
        g_resetDlaa = true;
        return true;
    }
    bool fullMotion = false;
    if (runDlaa || sssr::WantsFullMotion()) // [dlaa-optional] only DLSS and the SSSR denoiser read them
    {
        prof::Scope scope(context, "mvec");
        fullMotion = RunMvecPass(context, depthView.Get(), motionView.Get(), targetDesc.Width,
        targetDesc.Height, clipToPrevClip);
    }
    else
    {
        // Same pixel-stage unbind RunMvecPass does, so RC / SSSR / fog see the state they always saw.
        ID3D11ShaderResourceView* nullViews[4]{};
        ID3D11RenderTargetView* nullTargets[1]{};
        context->PSSetShaderResources(0, 4, nullViews);
        context->OMSetRenderTargets(1, nullTargets, nullptr);
        static bool logged = false;
        if (!logged) { Log("Full motion vectors skipped: DLAA off and the SSSR denoiser not in use."); logged = true; }
    }
    if (fullMotion)
    {
        constants.mvecScale = { 1.0f, 1.0f };
        constants.cameraMotionIncluded = sl::Boolean::eTrue;
    }
    {
        prof::Scope scope(context, "rc evaluate");
        rc::Evaluate(context, color.Get(), colorDesc, colorView.Get(), depthView.Get(),
            sssr::GBuffer(colorDesc.Width, colorDesc.Height), motionView.Get(), g_sssrCamera);  // before SSSR clears RT4
    }
    {
        prof::Scope scope(context, "sssr evaluate");
        sssr::Evaluate(context, color.Get(), colorDesc, colorView.Get(), depth.Get(), depthView.Get(), g_sssrCamera,
            fullMotion ? g_mvecTexture.Get() : nullptr, motionView.Get());
    }
    {
        prof::Scope scope(context, "vol evaluate");
        vol::Evaluate(context, color.Get(), colorDesc, depthView.Get(), &g_sssrCamera.clipToWorld.m[0][0], &g_sssrCamera.position.x);
    }
    if (!runDlaa)
    {
        static uint64_t nativeFrames = 0;
        if (++nativeFrames <= 3 || nativeFrames % 600 == 0)
            Log("Native TAA mode: effects ran before the game TAA (DLAA off); frames: " + std::to_string(nativeFrames));
        g_resetDlaa = true; // DLAA history is stale when it comes back on
        return true;
    }

    sl::ViewportHandle viewport(kViewportId);
    sl::DLSSOptions options{};
    options.mode = sl::DLSSMode::eDLAA;
    options.outputWidth = targetDesc.Width;
    options.outputHeight = targetDesc.Height;
    options.dlaaPreset = sl::DLSSPreset::ePresetM;
    options.colorBuffersHDR = sl::Boolean::eTrue;
    options.useAutoExposure = sl::Boolean::eTrue;
    options.alphaUpscalingEnabled = sl::Boolean::eFalse;
    if (!CheckResult(g_sl.dlssSetOptions(viewport, options), "slDLSSSetOptions"))
        return false;

    if (g_resetDlaa)
    {
        sl::DLSSOptimalSettings settings{};
        if (!CheckResult(g_sl.dlssGetOptimalSettings(options, settings), "slDLSSGetOptimalSettings"))
            return false;
        if (settings.optimalRenderWidth != targetDesc.Width || settings.optimalRenderHeight != targetDesc.Height)
        {
            Log("DLAA optimal settings did not preserve native resolution; original TAA will be used.");
            return false;
        }
    }

    sl::FrameToken* token = nullptr;
    if (!CheckResult(g_sl.getNewFrameToken(token, nullptr), "slGetNewFrameToken") || !token)
        return false;
    if (!CheckResult(g_sl.setConstants(constants, *token, viewport), "slSetConstants"))
        return false;

    const sl::Extent extent{ 0, 0, targetDesc.Width, targetDesc.Height };
    sl::Resource colorResource(sl::ResourceType::eTex2d, color.Get(), 0);
    sl::Resource outputResource(sl::ResourceType::eTex2d, g_dlaaOutput.Get(), 0);
    sl::Resource depthResource(sl::ResourceType::eTex2d, depth.Get(), 0);
    sl::Resource motionResource(sl::ResourceType::eTex2d, fullMotion ? g_mvecTexture.Get() : motion.Get(), 0);
    const sl::ResourceTag tags[] = {
        { &colorResource, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &extent },
        { &outputResource, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &extent },
        { &depthResource, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &extent },
        { &motionResource, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &extent }
    };
    if (!CheckResult(g_sl.setTagForFrame(*token, viewport, tags, 4, context), "slSetTagForFrame"))
        return false;
    const sl::BaseStructure* inputs[] = { &viewport };
    if (!CheckResult(g_sl.evaluateFeature(sl::kFeatureDLSS, *token, inputs, 1, context), "slEvaluateFeature"))
        return false;
    sssr::DrawPost(context, g_dlaaOutput.Get());
    taa::NoteDlaaFrame();

    g_resetDlaa = false;
    ++g_evaluatedFrames;
    if (g_evaluatedFrames <= 3 || g_evaluatedFrames % 300 == 0)
    {
        std::ostringstream text;
        text << "DLAA evaluation succeeded; evaluated TAA frames: " << g_evaluatedFrames
            << std::setprecision(4) << "; frame jitter: " << constants.jitterOffset.x << ", "
            << constants.jitterOffset.y << " (applied " << jitter.applied << ", scene buffer patches "
            << jitter.patches << ", rejected " << jitter.rejects << "); motion vectors: " << (fullMotion ? "full" : "raw");
        Log(text.str());
    }
    return true;
}

FrameJitter ResolveFrameJitter(const FrameJitter& recorded);

void ApplyDeferredTaa(ID3D11DeviceContext* context, const TaaCapture& capture)
{
    const FrameJitter jitter = ResolveFrameJitter(capture.jitter);
    // A native capture runs the effects only (its game TAA draw is in the rest of the list); a DLAA capture whose
    // DLAA was switched off before it executed keeps the game TAA result as is.
    const bool runDlaa = !capture.native;
    if (runDlaa && !g_dlaaEnabled.load())
        return;
    g_inTaaDraw = true;
    D3D11State state;
    state.Capture(context);
    ID3D11ShaderResourceView* color = capture.color.Get();
    ID3D11ShaderResourceView* depth = capture.depth.Get();
    ID3D11ShaderResourceView* motion = capture.motion.Get();
    ID3D11Buffer* constants = capture.constants.Get();
    ID3D11RenderTargetView* target = capture.target.Get();
    context->PSSetShaderResources(0, 1, &color);
    context->PSSetShaderResources(2, 1, &depth);
    context->PSSetShaderResources(3, 1, &motion);
    context->PSSetConstantBuffers(0, 1, &constants);
    context->OMSetRenderTargets(1, &target, nullptr);
    const bool evaluated = EvaluateDlaa(context, &capture.constantData, jitter, runDlaa, g_effectsWithoutDlaa.load());
    // [TAA] the frame's real jitter is known only now: our resolve's constants, before the TAA draw executes.
    if (capture.native && capture.preList) // not split: written at record time instead
        taa::WriteConstants(context, capture.taaPlan, jitter.x, jitter.y, jitter.applied);
    if (evaluated && runDlaa && target)
    {
        ComPtr<ID3D11Resource> targetResource;
        target->GetResource(&targetResource);
        if (targetResource)
            context->CopyResource(targetResource.Get(), g_dlaaOutput.Get());
    }
    state.Restore(context);
    g_inTaaDraw = false;
}

bool IsTaaBound(ID3D11DeviceContext* context)
{
    ComPtr<ID3D11PixelShader> shader;
    UINT instanceCount = 0;
    context->PSGetShader(&shader, nullptr, &instanceCount);
    return shader && shader.Get() == g_taaShader.Get();
}

// The jitter is computed for the TAA target size (DLAA or not).
void NoteJitterSize(ID3D11RenderTargetView* target)
{
    ComPtr<ID3D11Texture2D> texture;
    D3D11_TEXTURE2D_DESC desc{};
    if (!GetTargetTexture(target, texture, desc))
        return;
    g_jitterWidth = desc.Width;
    g_jitterHeight = desc.Height;
}

// [TAA] The game's TAA draw through taa::Draw (our resolve when the plan says so, else the game's draw as is).
template<typename OriginalDraw>
void DrawTaa(ID3D11DeviceContext* context, const taa::Plan& plan, OriginalDraw& originalDraw)
{
    if (!plan.resolve)
    {
        originalDraw();
        return;
    }
    taa::DrawHooks hooks{};
    hooks.user = &originalDraw;
    hooks.setPs = [](void*, ID3D11DeviceContext* c, ID3D11PixelShader* shader) {
        OriginalContextFunctions(c).psSetShader(c, shader, nullptr, 0);
    };
    hooks.draw = [](void* user) { (*static_cast<OriginalDraw*>(user))(); };
    taa::Draw(context, plan, hooks);
}

float Halton(uint32_t index, uint32_t base)
{
    float fraction = 1.0f;
    float result = 0.0f;
    while (index > 0)
    {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
        index /= base;
    }
    return result;
}

// ---------------------------------------------------------------------------------------------------
// Jitter epochs. Every scene-buffer patch uses one epoch (a number that selects the Halton offset) and is
// recorded against its context. When a command list is finished its epochs move to the list; when lists
// execute on the immediate context their epochs accumulate for the frame. At the TAA point every scene
// list of the frame has executed, so we know exactly which offsets the frame was rendered with. A frame
// that mixes epochs had part of its geometry shifted differently (depth-prepass vs lit-pass mismatch).
std::atomic_uint32_t g_jitterEpoch = 0;
bool g_presentHooked = false;
using EpochCounts = std::unordered_map<uint32_t, uint32_t>;
std::mutex g_epochMutex;
std::unordered_map<ID3D11DeviceContext*, EpochCounts> g_contextEpochs;
std::unordered_map<ID3D11CommandList*, EpochCounts> g_listEpochs;
EpochCounts g_frameEpochs; // immediate context only (guarded by g_epochMutex as well)

std::array<float, 2> JitterForEpoch(uint32_t epoch)
{
    // DLAA: 8 phases, full amplitude (as before). New TAA: [TAA] JitterPhases / JitterScale.
    const bool dlaa = g_dlaaEnabled.load();
    const uint32_t phases = dlaa ? 8u : std::max(1u, taa::JitterPhases());
    const float scale = dlaa ? 1.0f : taa::JitterScale();
    const uint32_t phase = epoch % phases + 1;
    return { scale * (Halton(phase, 2) - 0.5f), scale * (Halton(phase, 3) - 0.5f) };
}

void AdvanceJitterEpoch()
{
    const uint32_t epoch = g_jitterEpoch.fetch_add(1) + 1;
    const auto offset = JitterForEpoch(epoch);
    g_jitterX = offset[0];
    g_jitterY = offset[1];
}

void NoteEpoch(ID3D11DeviceContext* context, uint32_t epoch)
{
    std::lock_guard lock(g_epochMutex);
    if (context == g_context.Get())
        ++g_frameEpochs[epoch];
    else
        ++g_contextEpochs[context][epoch];
}

void MoveContextEpochsToList(ID3D11DeviceContext* context, ID3D11CommandList* list)
{
    std::lock_guard lock(g_epochMutex);
    const auto found = g_contextEpochs.find(context);
    if (found == g_contextEpochs.end())
        return;
    if (list)
    {
        auto& target = g_listEpochs[list];
        for (const auto& [epoch, count] : found->second)
            target[epoch] += count;
    }
    g_contextEpochs.erase(found);
}

void MergeListEpochsIntoFrame(ID3D11CommandList* list)
{
    std::lock_guard lock(g_epochMutex);
    const auto found = g_listEpochs.find(list);
    if (found == g_listEpochs.end())
        return;
    for (const auto& [epoch, count] : found->second)
        g_frameEpochs[epoch] += count;
    g_listEpochs.erase(found);
}

// Called at the TAA point on the immediate context, after all of the frame's scene lists executed.
// Returns the jitter the frame was actually rendered with and logs frames that mixed offsets.
FrameJitter ResolveFrameJitter(const FrameJitter& recorded)
{
    EpochCounts epochs;
    {
        std::lock_guard lock(g_epochMutex);
        epochs.swap(g_frameEpochs);
    }
    // TAA-execute boundary: everything the GPU has consumed for this frame is in `epochs`, so draws
    // recorded from now on (including the small batch the game records before Present) belong to the
    // next frame and get the next offset.
    if (g_jitterBoundary.load() == kBoundaryTaaExecute)
        AdvanceJitterEpoch();
    static uint64_t frames = 0;
    static uint64_t mixedFrames = 0;
    static uint32_t mixedLogs = 0;
    ++frames;
    FrameJitter result = recorded;
    uint32_t total = 0;
    uint32_t best = 0;
    uint32_t bestEpoch = 0;
    for (const auto& [epoch, count] : epochs)
    {
        total += count;
        if (count > best)
        {
            best = count;
            bestEpoch = epoch;
        }
    }
    const bool mixed = epochs.size() > 1;
    if (mixed)
    {
        ++mixedFrames;
        if (mixedLogs < 20)
        {
            ++mixedLogs;
            std::ostringstream text;
            text << "MIXED jitter in one frame (boundary " << BoundaryName()
                 << "): epoch:patches";
            for (const auto& [epoch, count] : epochs)
                text << ' ' << epoch << ':' << count;
            text << "; TAA recorded at epoch " << recorded.epoch;
            Log(text.str());
        }
    }
    if (frames % 300 == 0)
    {
        std::ostringstream text;
        text << "Jitter consistency: " << mixedFrames << " of the last 300 frames mixed offsets (boundary "
             << BoundaryName() << ", Present hooked " << g_presentHooked
             << "); this frame " << total << " patches, epoch " << bestEpoch
             << (bestEpoch == recorded.epoch ? " (= TAA record epoch)" : " (differs from TAA record epoch)");
        Log(text.str());
        mixedFrames = 0;
    }
    if (total == 0)
    {
        result.applied = false;
        result.x = result.y = 0.0f;
        result.patches = 0;
        return result;
    }
    const auto offset = JitterForEpoch(bestEpoch);
    result.applied = g_jitterEnabled.load();
    result.x = result.applied ? offset[0] : 0.0f;
    result.y = result.applied ? offset[1] : 0.0f;
    result.patches = total;
    result.epoch = bestEpoch;
    return result;
}

// Called when a frame's TAA draw is recorded. Snapshots the counters and, in TAA-boundary mode, advances
// the jitter epoch for the next frame. The reported jitter is later replaced by ResolveFrameJitter.
FrameJitter CloseRecordedFrame()
{
    FrameJitter used;
    used.patches = g_projectionJitterUpdates.exchange(0);
    const uint32_t rejects = g_projectionRejects.exchange(0);
    used.rejects = rejects;
    const uint32_t noOverwrite = g_projectionNoOverwrite.exchange(0);
    const uint32_t repatches = g_projectionRepatches.exchange(0);
    static uint32_t closedFrames = 0;
    if (repatches > 0 && ++closedFrames % 300 == 1)
    {
        Log("Stacked-jitter repairs this frame: " + std::to_string(repatches) + " (NO_OVERWRITE patches " +
            std::to_string(noOverwrite) + ")");
    }
    used.epoch = g_jitterEpoch.load();
    used.applied = g_jitterEnabled.load() && used.patches > 0;
    const auto current = JitterForEpoch(used.epoch);
    used.x = used.applied ? current[0] : 0.0f;
    used.y = used.applied ? current[1] : 0.0f;
    if (g_jitterBoundary.load() == kBoundaryTaaRecord ||
        (g_jitterBoundary.load() == kBoundaryPresent && !g_presentHooked))
        AdvanceJitterEpoch();
    static uint32_t logged = 0;
    static uint32_t lastPatches = 0;
    if (logged < 12 || (used.patches != lastPatches && logged < 64))
    {
        ++logged;
        std::ostringstream text;
        text << std::setprecision(4) << "Recorded frame closed: jitter " << used.x << ", " << used.y
             << ", scene buffer patches " << used.patches << " (previous frame " << lastPatches
             << "), rejected non-camera projections " << rejects << ", NO_OVERWRITE patches "
             << noOverwrite << ", stacked-jitter repairs " << repatches;
        Log(text.str());
    }
    lastPatches = used.patches;
    return used;
}

// key identifies the destination buffer; source is the map type (0 for UpdateSubresource).
void JitterSceneConstants(ID3D11DeviceContext* context, void* data, UINT size, const void* key, UINT source)
{
    if (!data || size < 80 || !JitterActive())
        return;
    const UINT jitterWidth = g_jitterWidth.load();
    const UINT jitterHeight = g_jitterHeight.load();
    const auto* values = static_cast<const float*>(data);
    static std::atomic_uint32_t diagnosticCount = 0;
    if (g_evaluatedFrames > 120 && diagnosticCount.fetch_add(1) < 12)
    {
        std::ostringstream text;
        text << "Constant buffer candidate (" << size << " bytes):" << std::setprecision(6);
        for (size_t i = 0; i < 20; ++i)
            text << ' ' << values[i];
        Log(text.str());
    }
    if (!std::all_of(values, values + 20, [](float value) { return std::isfinite(value); }) ||
        std::fabs(values[3]) > 0.0001f || std::fabs(values[7]) > 0.0001f ||
        values[11] >= -0.000001f || std::fabs(values[15]) > 0.0001f)
        return;
    bool absoluteCamera = true;
    bool relativeCamera = true;
    for (size_t i = 0; i < 3; ++i)
    {
        absoluteCamera = absoluteCamera &&
            std::fabs(values[16 + i] - g_sceneCameraPosition[i].load()) <= 0.001f;
        relativeCamera = relativeCamera && std::fabs(values[16 + i]) <= 0.001f;
    }
    if (!absoluteCamera && !relativeCamera)
        return;

    // Only the main camera may be jittered. Perspective shadow/light projections pass the checks above,
    // and jittering those without the matching lookup matrix flips shadow tests (whole-floor flicker).
    // Main camera rows: |row3.xyz| = 1 (unit forward), |row0.xyz| / |row1.xyz| = height / width
    // (m00 / m11 with an orthonormal view), row2.w = -near * far / (far - near) ~= -near.
    const auto length3 = [&](size_t row) {
        return std::sqrt(values[row * 4] * values[row * 4] + values[row * 4 + 1] * values[row * 4 + 1] +
            values[row * 4 + 2] * values[row * 4 + 2]);
    };
    const float row0 = length3(0);
    const float row1 = length3(1);
    const float row3 = length3(3);
    const float screenAspect = static_cast<float>(jitterHeight) / static_cast<float>(jitterWidth);
    const float nearPlane = g_sceneNear.load();
    const bool unitForward = std::fabs(row3 - 1.0f) < 0.01f;
    const bool aspectMatches = row1 > 0.0f && std::fabs(row0 / row1 - screenAspect) < 0.02f * screenAspect;
    const bool nearMatches = !(nearPlane > 0.0f) || std::fabs(values[11] + nearPlane) < 0.05f * nearPlane;
    if (!unitForward || !aspectMatches || !nearMatches)
    {
        ++g_projectionRejects;
        static std::mutex signatureMutex;
        static std::unordered_set<uint64_t> signatures;
        const uint64_t signature = (static_cast<uint64_t>(size) << 48) ^
            (static_cast<uint64_t>(std::lround(row0 * 100.0f) & 0xFFFF) << 32) ^
            (static_cast<uint64_t>(std::lround(row1 * 100.0f) & 0xFFFF) << 16) ^
            static_cast<uint64_t>(std::lround(row3 * 100.0f) & 0xFFFF);
        bool newSignature = false;
        {
            std::lock_guard lock(signatureMutex);
            if (signatures.size() < 32)
                newSignature = signatures.insert(signature).second;
        }
        if (newSignature)
        {
            std::ostringstream text;
            text << std::setprecision(6) << "Rejected non-camera projection buffer (" << size << " bytes): |row0| "
                 << row0 << " |row1| " << row1 << " |row3| " << row3 << " row2.w " << values[11] << " (near "
                 << nearPlane << ", aspect " << screenAspect << "):";
            for (size_t i = 0; i < 20; ++i)
                text << ' ' << values[i];
            Log(text.str());
        }
        return;
    }
    static std::atomic_uint32_t matchLogs = 0;
    if (matchLogs.fetch_add(1) < 3)
    {
        std::ostringstream text;
        text << (relativeCamera ? "Matched camera-relative" : "Matched absolute-camera")
             << " scene projection buffer (" << size << " bytes), pre-jitter [2]=" << values[2]
             << " [6]=" << values[6] << ":" << std::setprecision(6);
        for (size_t i = 0; i < 20; ++i)
            text << ' ' << values[i];
        Log(text.str());
    }
    // The matched buffer is a camera-relative view-projection stored as rows (clip = M * p): row 3
    // ([12..15]) produces clip w. A screen-space subpixel shift is clip.xy += offset * clip.w, i.e.
    // row0 += dx * row3 and row1 -= dy * row3 (y down), independent of view direction or handedness.
    // On screen this moves the image by (+jitterX, +jitterY) pixels, x right / y down.
    //
    // A partial update (NO_OVERWRITE map that leaves the matrix alone) hands us the matrix we already
    // jittered. Patching it again stacks offsets (2x, 3x jitter), so the depth prepass and the lit pass of
    // the same surface disagree and depth-equal tests fail on whole surfaces. Remember the original and
    // the patched rows per buffer; if the incoming rows are our own output, rebuild from the original.
    auto* matrix = static_cast<float*>(data);
    struct PatchRecord
    {
        std::array<float, 8> original;
        std::array<float, 8> patched;
    };
    static std::mutex patchMutex;
    static std::unordered_map<const void*, PatchRecord> patchRecords;
    std::lock_guard patchLock(patchMutex);
    auto& record = patchRecords[key];
    std::array<float, 8> incoming{};
    std::memcpy(incoming.data(), matrix, sizeof(incoming));
    if (incoming == record.patched)
    {
        std::memcpy(matrix, record.original.data(), sizeof(incoming));
        ++g_projectionRepatches;
    }
    else
        record.original = incoming;

    const uint32_t epoch = g_jitterEpoch.load();
    const auto offset = JitterForEpoch(epoch);
    const float dx = 2.0f * offset[0] / static_cast<float>(jitterWidth);
    const float dy = 2.0f * offset[1] / static_cast<float>(jitterHeight);
    NoteEpoch(context, epoch);
    for (size_t i = 0; i < 4; ++i)
    {
        matrix[i] += dx * values[12 + i];
        matrix[4 + i] -= dy * values[12 + i];
    }
    std::memcpy(record.patched.data(), matrix, sizeof(incoming));
    ++g_projectionJitterUpdates;
    if (source == D3D11_MAP_WRITE_NO_OVERWRITE)
        ++g_projectionNoOverwrite;
}

template<typename GameDraw>
void DrawCommon(ID3D11DeviceContext* context, GameDraw gameDraw)
{
    // [Prof] Cpu timers: the whole hook, and the original D3D draw calls inside it (the game's and our replays').
    const int64_t cpuBegin = prof::CpuDrawBegin();
    struct CpuEnd
    {
        int64_t begin;
        ~CpuEnd() { prof::CpuDrawEnd(begin); }
    } cpuEnd{ cpuBegin };
    auto originalDraw = [&] {
        if (!cpuBegin)
        {
            gameDraw();
            return;
        }
        const int64_t start = prof::CpuNow();
        gameDraw();
        prof::CpuAdd(prof::Cpu::DrawD3D, prof::CpuNow() - start);
    };
    using OriginalDraw = decltype(originalDraw);
    prof::OnWork(context, true);
    lights::OnDraw(context);
    aoprobe::OnDraw(context);
    vol::OnDraw(context);
    reflect::OnDraw(context);
    dof::DrawScope dofScope(context);         // before tonemap's: it sees the bound program before any substitution
    tonemap::DrawScope tonemapScope(context); // restores a substituted cb0 after the draw
    playerlit::DrawScope playerlitScope(context); // PS b3 = player boost for the player's draws
    reflect::DrawScope reflectScope(context); // planar reflection: lowered clip plane at VS b2, restored after
    foliage::DrawScope foliageScope(context); // [Foliage] per-piece wind at VS b5 (before the shadow replays)
    {
        prof::Suppress suppress(context); // per-draw replays bind their own targets: no segments
        // true: the game's draw is not issued here. Either the far-cascade cache restores this cascade from its
        // cached depth, or SunTwoSidedFused already issued it (one draw for front and back faces).
        if (pshadow::OnDraw(context, [](void* user) { (*static_cast<OriginalDraw*>(user))(); }, &originalDraw))
        {
            prof::CpuAdd(prof::Cpu::SkippedDraw, 0);
            return;
        }
    }
    if (t_recording.context == context)
        ++t_recording.drawsAfterTaa;
    if (!IsTaaBound(context) || g_inTaaDraw || !g_deviceReady)
    {
        originalDraw();
        return;
    }
    if (t_recording.context == context)
        --t_recording.drawsAfterTaa;
    if (context != g_context.Get())
    {
        TaaCapture capture;
        context->PSGetShaderResources(0, 1, &capture.color);
        context->PSGetShaderResources(2, 1, &capture.depth);
        context->PSGetShaderResources(3, 1, &capture.motion);
        context->PSGetConstantBuffers(0, 1, &capture.constants);
        context->OMGetRenderTargets(1, &capture.target, nullptr);
        g_constantStore.Copy(capture.constants.Get(), capture.constantData);
        NoteJitterSize(capture.target.Get());
        capture.jitter = CloseRecordedFrame();
        capture.seq = ++g_taaSeq;
        static uint64_t deferredTaaDraws = 0;
        ++deferredTaaDraws;
        if (deferredTaaDraws <= 5)
        {
            std::ostringstream text;
            text << "TAA draw recorded on deferred context " << context << "; main context " << g_context.Get();
            Log(text.str());
        }
        // Native TAA mode: close the list BEFORE the game TAA draw (FinishCommandList TRUE keeps the bound
        // state for the draw below), so at execute time the effects (fog draws into the TAA input) run first.
        // [TAA] the new resolve needs the split too (its constants are written between the two halves).
        const bool native = !g_dlaaEnabled.load() && (g_effectsWithoutDlaa.load() || taa::WantsSplit());
        capture.native = native;
        bool split = false;
        if (native && g_splitCommandLists)
        {
            const auto finish = OriginalContextFunctions(context).finishCommandList;
            suncache::OnFinish(context);
            prof::OnFinish(context);
            if (finish && SUCCEEDED(finish(context, TRUE, &capture.preList)) && capture.preList)
            {
                split = true;
                MoveContextEpochsToList(context, capture.preList.Get());
                rc::OnFinishCommandList(context, capture.preList.Get());
            }
            else
            {
                capture.preList.Reset();
                static bool logged = false;
                if (!logged) { Log("Could not split before the TAA draw; native-mode effects run after the list (fog late)."); logged = true; }
            }
        }
        if (!g_dlaaEnabled.load())
        {
            capture.taaPlan = taa::MakePlan(context, capture.seq);
            if (!split) // no execute-time hook before this draw: the record-time jitter has to do
                taa::WriteConstants(context, capture.taaPlan, capture.jitter.x, capture.jitter.y, capture.jitter.applied);
        }
        DrawTaa(context, capture.taaPlan, originalDraw);

        // Close the command list right after the TAA draw. At execute time the first half runs, DLAA
        // overwrites the TAA target, and only then does the rest of the post chain read it.
        if (!native && g_splitCommandLists && g_dlaaEnabled.load())
        {
            const auto finish = OriginalContextFunctions(context).finishCommandList;
            suncache::OnFinish(context);
            prof::OnFinish(context);
            if (finish && SUCCEEDED(finish(context, TRUE, &capture.preList)) && capture.preList)
            {
                split = true;
                MoveContextEpochsToList(context, capture.preList.Get());
                rc::OnFinishCommandList(context, capture.preList.Get());
            }
            else
            {
                capture.preList.Reset();
                static bool logged = false;
                if (!logged) { Log("Could not split the TAA command list; DLAA result will be copied late."); logged = true; }
            }
        }
        {
            std::lock_guard lock(g_taaCaptureMutex);
            g_recordingTaa[context].push_back(std::move(capture));
        }
        t_recording.context = context;
        t_recording.drawsAfterTaa = 0;
        t_recording.split = split;
        t_recording.discardedSinceSplit.clear();
        return;
    }
    static uint64_t taaDraws = 0;
    ++taaDraws;
    if (taaDraws <= 5)
        Log("TAA draw intercepted.");
    if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
    {
        originalDraw();
        return;
    }
    {
        ComPtr<ID3D11RenderTargetView> targetView;
        context->OMGetRenderTargets(1, &targetView, nullptr);
        NoteJitterSize(targetView.Get());
    }
    if (!g_dlaaEnabled.load())
    {
        FrameJitter jitter{};
        g_inTaaDraw = true;
        if (g_effectsWithoutDlaa.load() || taa::WantsSplit())
        {
            jitter = ResolveFrameJitter(CloseRecordedFrame());
            D3D11State state;
            state.Capture(context);
            EvaluateDlaa(context, nullptr, jitter, false, g_effectsWithoutDlaa.load());
            state.Restore(context);
        }
        const taa::Plan plan = taa::MakePlan(context, ++g_taaSeq);
        taa::WriteConstants(context, plan, jitter.x, jitter.y, jitter.applied);
        DrawTaa(context, plan, originalDraw);
        g_inTaaDraw = false;
        return;
    }

    g_inTaaDraw = true;
    const FrameJitter jitter = ResolveFrameJitter(CloseRecordedFrame());
    D3D11State state;
    state.Capture(context);
    const bool evaluated = EvaluateDlaa(context, nullptr, jitter);
    state.Restore(context);
    originalDraw();
    if (evaluated)
    {
        ComPtr<ID3D11RenderTargetView> targetView;
        context->OMGetRenderTargets(1, &targetView, nullptr);
        ComPtr<ID3D11Resource> target;
        if (targetView)
            targetView->GetResource(&target);
        if (target)
            context->CopyResource(target.Get(), g_dlaaOutput.Get());
    }
    g_inTaaDraw = false;
}

void STDMETHODCALLTYPE DrawHook(ID3D11DeviceContext* context, UINT vertexCount, UINT startVertex)
{
    static bool anyLogged = false;
    if (!anyLogged) { Log("Draw hook is active."); anyLogged = true; }
    foliage::SetDrawArgs(false, vertexCount, startVertex, 0, 1);
    DrawCommon(context, [&] { OriginalContextFunctions(context).draw(context, vertexCount, startVertex); });
}

void STDMETHODCALLTYPE DrawIndexedHook(ID3D11DeviceContext* context, UINT indexCount, UINT startIndex,
    INT baseVertex)
{
    static bool anyLogged = false;
    if (!anyLogged) { Log("DrawIndexed hook is active."); anyLogged = true; }
    foliage::SetDrawArgs(true, indexCount, startIndex, baseVertex, 1);
    DrawCommon(context, [&] {
        OriginalContextFunctions(context).drawIndexed(context, indexCount, startIndex, baseVertex);
    });
}

void STDMETHODCALLTYPE DrawInstancedHook(ID3D11DeviceContext* context, UINT vertexCountPerInstance,
    UINT instanceCount, UINT startVertex, UINT startInstance)
{
    foliage::SetDrawArgs(false, vertexCountPerInstance, startVertex, 0, instanceCount);
    DrawCommon(context, [&] {
        OriginalContextFunctions(context).drawInstanced(context, vertexCountPerInstance, instanceCount, startVertex,
            startInstance);
    });
}

void STDMETHODCALLTYPE DrawIndexedInstancedHook(ID3D11DeviceContext* context, UINT indexCountPerInstance,
    UINT instanceCount, UINT startIndex, INT baseVertex, UINT startInstance)
{
    foliage::SetDrawArgs(true, indexCountPerInstance, startIndex, baseVertex, instanceCount);
    DrawCommon(context, [&] {
        OriginalContextFunctions(context).drawIndexedInstanced(context, indexCountPerInstance, instanceCount,
            startIndex, baseVertex, startInstance);
    });
}

void STDMETHODCALLTYPE DrawAutoHook(ID3D11DeviceContext* context)
{
    static bool anyLogged = false;
    if (!anyLogged) { Log("DrawAuto hook is active."); anyLogged = true; }
    DrawCommon(context, [&] { OriginalContextFunctions(context).drawAuto(context); });
}

void STDMETHODCALLTYPE DrawIndexedInstancedIndirectHook(ID3D11DeviceContext* context, ID3D11Buffer* arguments,
    UINT offset)
{
    DrawCommon(context, [&] {
        OriginalContextFunctions(context).drawIndexedInstancedIndirect(context, arguments, offset);
    });
}

void STDMETHODCALLTYPE DrawInstancedIndirectHook(ID3D11DeviceContext* context, ID3D11Buffer* arguments, UINT offset)
{
    DrawCommon(context, [&] { OriginalContextFunctions(context).drawInstancedIndirect(context, arguments, offset); });
}

HRESULT STDMETHODCALLTYPE MapHook(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource,
    D3D11_MAP mapType, UINT mapFlags, D3D11_MAPPED_SUBRESOURCE* mapped)
{
    // After a split, the second half is a new command list: deferred contexts require the first map of a
    // dynamic resource in each list to be WRITE_DISCARD, so promote NO_OVERWRITE until it has been discarded.
    if (t_recording.split && t_recording.context == context && resource)
    {
        if (mapType == D3D11_MAP_WRITE_DISCARD)
            t_recording.discardedSinceSplit.insert(resource);
        else if (mapType == D3D11_MAP_WRITE_NO_OVERWRITE && t_recording.discardedSinceSplit.insert(resource).second)
        {
            mapType = D3D11_MAP_WRITE_DISCARD;
            static std::atomic_uint32_t promoted = 0;
            if (promoted.fetch_add(1) < 5)
                Log("Promoted a NO_OVERWRITE map to WRITE_DISCARD after the TAA command list split.");
        }
    }
    prof::CpuTimer cpu(prof::Cpu::MapHook);
    const int64_t d3dStart = cpu.On() ? prof::CpuNow() : 0;
    const HRESULT result = OriginalContextFunctions(context).map(context, resource, subresource, mapType, mapFlags, mapped);
    if (d3dStart)
        cpu.Exclude(prof::CpuNow() - d3dStart);
    if (SUCCEEDED(result))
    {
        lights::OnWrite(context, resource, mapType == D3D11_MAP_WRITE_DISCARD ? 0
            : mapType == D3D11_MAP_WRITE_NO_OVERWRITE ? 1 : 2);
        pshadow::OnMap(context, resource, mapType, mapped);
        reflect::OnMap(context, resource, mapType, mapped);
    }
    if (FAILED(result) || !mapped || !mapped->pData ||
        (mapType != D3D11_MAP_WRITE_DISCARD && mapType != D3D11_MAP_WRITE_NO_OVERWRITE && mapType != D3D11_MAP_WRITE))
        return result;
    ID3D11Buffer* const buffer = BufferOf(resource);
    if (!buffer)
        return result;
    D3D11_BUFFER_DESC desc{};
    buffer->GetDesc(&desc);
    // g_inTaaDraw: our own passes (SSSR constants hold clipToWorld + projection) must never feed the jitter matcher.
    if (desc.ByteWidth < 80 || !(desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) || g_inTaaDraw)
        return result;
    g_constantStore.OnMap(context, resource, buffer, mapped->pData, desc.ByteWidth, static_cast<uint32_t>(mapType));
    return result;
}

void STDMETHODCALLTYPE UnmapHook(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource)
{
    prof::CpuTimer cpu(prof::Cpu::UnmapHook);
    pshadow::OnUnmap(context, resource);
    reflect::OnUnmap(context, resource);
    const ccap::Mapped pending = g_constantStore.TakeMapped(context, resource);
    if (pending.buffer)
    {
        JitterSceneConstants(context, pending.data, pending.size, pending.buffer, pending.type);
        g_constantStore.Write(pending.buffer, pending.data, 0, pending.size, pending.size);
    }
    const int64_t d3dStart = cpu.On() ? prof::CpuNow() : 0;
    OriginalContextFunctions(context).unmap(context, resource, subresource);
    if (d3dStart)
        cpu.Exclude(prof::CpuNow() - d3dStart);
}

void STDMETHODCALLTYPE UpdateSubresourceHook(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource,
    const D3D11_BOX* destinationBox, const void* data, UINT rowPitch, UINT depthPitch)
{
    prof::CpuTimer cpu(prof::Cpu::UpdateHook);
    lights::OnWrite(context, resource, 3);
    reflect::OnUpdateSubresource(context, resource, destinationBox, data);
    thread_local std::vector<std::byte> jitteredData; // reused: this hook runs for every constant write
    if (data)
    {
        if (ID3D11Buffer* const buffer = BufferOf(resource))
        {
            D3D11_BUFFER_DESC desc{};
            buffer->GetDesc(&desc);
            const UINT left = destinationBox ? destinationBox->left : 0;
            const UINT right = destinationBox ? destinationBox->right : desc.ByteWidth;
            // The copy only exists for the jitter patch; JitterSceneConstants does nothing under these conditions.
            const bool mayJitter = JitterActive();
            if (mayJitter && (desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) && desc.ByteWidth >= 80 &&
                left == 0 && right == desc.ByteWidth)
            {
                jitteredData.resize(desc.ByteWidth);
                std::memcpy(jitteredData.data(), data, desc.ByteWidth);
                JitterSceneConstants(context, jitteredData.data(), desc.ByteWidth, buffer, 0);
                data = jitteredData.data();
            }
            if ((desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) && desc.ByteWidth >= 80 &&
                left <= right && right <= desc.ByteWidth)
            {
                g_constantStore.Write(buffer, data, left, right - left, desc.ByteWidth);
            }
        }
    }
    const int64_t d3dStart = cpu.On() ? prof::CpuNow() : 0;
    OriginalContextFunctions(context).updateSubresource(context, resource, subresource, destinationBox, data, rowPitch,
        depthPitch);
    if (d3dStart)
        cpu.Exclude(prof::CpuNow() - d3dStart);
}

void STDMETHODCALLTYPE ExecuteCommandListHook(ID3D11DeviceContext* context, ID3D11CommandList* commandList,
    BOOL restoreContextState)
{
    const auto originalExecute = OriginalContextFunctions(context).executeCommandList;
    // [Prof]: CPU time inside the call, and a GPU stamp after it (what follows is the render thread between lists).
    const auto execute = [&](ID3D11DeviceContext* c, ID3D11CommandList* list, BOOL restore) {
        {
            prof::CpuTimer cpu(prof::Cpu::Execute);
            originalExecute(c, list, restore);
        }
        prof::OnExecuted(c);
    };
    prof::OnExecute(context);
    aoprobe::OnExecuteCommandList(context, commandList);
    vol::OnExecuteCommandList(context, commandList);
    std::vector<TaaCapture> captures;
    float nextEye[3];
    bool haveEye = false;
    {
        std::lock_guard lock(g_taaCaptureMutex);
        const auto found = g_commandListTaa.find(commandList);
        if (found != g_commandListTaa.end())
        {
            captures = std::move(found->second);
            g_commandListTaa.erase(found);
        }
        // The next frame's eye: this list's own TAA capture, else the oldest recorded capture not yet executed
        // (everything older already executed, so it belongs to the frame whose lists run next).
        const TaaCapture* next = captures.empty() ? nullptr : &captures.front();
        const auto consider = [&](const std::vector<TaaCapture>& list) {
            for (const auto& c : list)
                if (!next || c.seq < next->seq)
                    next = &c;
        };
        if (!next)
        {
            for (const auto& [list, pending] : g_commandListTaa)
                consider(pending);
            for (const auto& [ctx, pending] : g_recordingTaa)
                consider(pending);
        }
        if (next && next->constantData.size() >= 1260)
        {
            std::memcpy(nextEye, next->constantData.data() + 1248, sizeof(nextEye));
            haveEye = std::isfinite(nextEye[0]) && std::isfinite(nextEye[1]) && std::isfinite(nextEye[2]);
        }
    }
    const bool immediate = context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    if (captures.empty())
    {
        if (immediate)
            rc::BeforeExecuteList(context, commandList, haveEye ? nextEye : nullptr);
        execute(context, commandList, restoreContextState);
        MergeListEpochsIntoFrame(commandList);
        return;
    }
    static uint64_t executedTaaLists = 0;
    if (++executedTaaLists <= 5)
        Log(captures.front().preList ? "Executing split TAA command list; DLAA inserted after the TAA draw."
            : "Executing captured TAA command list; applying deferred DLAA after it.");
    // Split captures: run the part up to the TAA draw, overwrite the TAA target with DLAA, continue.
    for (const auto& capture : captures)
    {
        if (!capture.preList)
            continue;
        if (immediate)
            rc::BeforeExecuteList(context, capture.preList.Get(), haveEye ? nextEye : nullptr);
        execute(context, capture.preList.Get(), restoreContextState);
        MergeListEpochsIntoFrame(capture.preList.Get());
        ApplyDeferredTaa(context, capture);
    }
    // Split: this is the rest after the TAA draw (the next frame's eye is unknown here). Not split: the whole list,
    // lit draws included, belongs to this capture's frame.
    const bool split = std::any_of(captures.begin(), captures.end(), [](const TaaCapture& c) { return bool(c.preList); });
    if (immediate)
        rc::BeforeExecuteList(context, commandList, !split && haveEye ? nextEye : nullptr);
    execute(context, commandList, restoreContextState);
    MergeListEpochsIntoFrame(commandList);
    for (const auto& capture : captures)
        if (!capture.preList)
            ApplyDeferredTaa(context, capture);
}

HRESULT STDMETHODCALLTYPE FinishCommandListHook(ID3D11DeviceContext* context, BOOL restoreContextState,
    ID3D11CommandList** commandList)
{
    suncache::OnFinish(context); // before the profiler closes its queries: a capture pass may still be recorded
    prof::OnFinish(context);
    const HRESULT result = OriginalContextFunctions(context).finishCommandList(context, restoreContextState, commandList);
    MoveContextEpochsToList(context, SUCCEEDED(result) && commandList ? *commandList : nullptr);
    rc::OnFinishCommandList(context, SUCCEEDED(result) && commandList ? *commandList : nullptr);
    aoprobe::OnFinishCommandList(context, SUCCEEDED(result) && commandList ? *commandList : nullptr);
    vol::OnFinishCommandList(context, SUCCEEDED(result) && commandList ? *commandList : nullptr);
    if (!restoreContextState)
        sssr::OnClearState(context);  // the deferred context is back to default state
    if (t_recording.context == context)
    {
        static uint32_t logged = 0;
        static uint32_t lastDraws = UINT32_MAX;
        if (logged < 5 || (t_recording.drawsAfterTaa != lastDraws && logged < 20))
        {
            ++logged;
            Log("Draws recorded after the TAA draw in its command list: " +
                std::to_string(t_recording.drawsAfterTaa) + (t_recording.split ? " (split)" : " (not split)"));
        }
        lastDraws = t_recording.drawsAfterTaa;
        t_recording = RecordingState{};
    }
    std::lock_guard lock(g_taaCaptureMutex);
    const auto found = g_recordingTaa.find(context);
    if (found == g_recordingTaa.end())
        return result;
    if (SUCCEEDED(result) && commandList && *commandList)
        g_commandListTaa[*commandList] = std::move(found->second);
    g_recordingTaa.erase(found);
    return result;
}

bool HookContext(ID3D11DeviceContext* context)
{
    std::lock_guard initLock(g_initMutex);
    void** vtable = *reinterpret_cast<void***>(context);
    {
        std::lock_guard lock(g_contextMutex);
        if (g_contextOriginals.contains(vtable))
            return true;
    }
    ContextOriginals originals{};
    struct HookSpec
    {
        UINT index;
        void* detour;
        void** original;
        const char* name;
    };
    const HookSpec specs[] = {
        { 9, &PSSetShaderHook, reinterpret_cast<void**>(&originals.psSetShader), "PSSetShader" },
        { 11, &VSSetShaderHook, reinterpret_cast<void**>(&originals.vsSetShader), "VSSetShader" },
        { 12, &DrawIndexedHook, reinterpret_cast<void**>(&originals.drawIndexed), "DrawIndexed" },
        { 13, &DrawHook, reinterpret_cast<void**>(&originals.draw), "Draw" },
        { 14, &MapHook, reinterpret_cast<void**>(&originals.map), "Map" },
        { 15, &UnmapHook, reinterpret_cast<void**>(&originals.unmap), "Unmap" },
        { 20, &DrawIndexedInstancedHook, reinterpret_cast<void**>(&originals.drawIndexedInstanced),
            "DrawIndexedInstanced" },
        { 21, &DrawInstancedHook, reinterpret_cast<void**>(&originals.drawInstanced), "DrawInstanced" },
        { 38, &DrawAutoHook, reinterpret_cast<void**>(&originals.drawAuto), "DrawAuto" },
        { 39, &DrawIndexedInstancedIndirectHook, reinterpret_cast<void**>(&originals.drawIndexedInstancedIndirect),
            "DrawIndexedInstancedIndirect" },
        { 40, &DrawInstancedIndirectHook, reinterpret_cast<void**>(&originals.drawInstancedIndirect),
            "DrawInstancedIndirect" },
        { 48, &UpdateSubresourceHook, reinterpret_cast<void**>(&originals.updateSubresource), "UpdateSubresource" },
        { 58, &ExecuteCommandListHook, reinterpret_cast<void**>(&originals.executeCommandList),
            "ExecuteCommandList" },
        { 114, &FinishCommandListHook, reinterpret_cast<void**>(&originals.finishCommandList), "FinishCommandList" }
    };
    for (const auto& spec : specs)
    {
        const auto existing = std::find_if(g_contextHookRecords.begin(), g_contextHookRecords.end(),
            [&](const ContextHookRecord& record) {
                return record.target == vtable[spec.index] && record.detour == spec.detour;
            });
        if (existing != g_contextHookRecords.end())
        {
            *spec.original = existing->original;
            continue;
        }
        const MH_STATUS created = MH_CreateHook(vtable[spec.index], spec.detour, spec.original);
        if (created != MH_OK)
        {
            Log(std::string("MH_CreateHook failed for deferred ") + spec.name + ": " + MH_StatusToString(created));
            return false;
        }
        g_contextHookRecords.push_back({ vtable[spec.index], spec.detour, *spec.original });
    }
    {
        std::lock_guard lock(g_contextMutex);
        g_contextOriginals[vtable] = originals;
        g_contextOriginalsGeneration.fetch_add(1, std::memory_order_release);
    }
    for (const auto& spec : specs)
    {
        const MH_STATUS enabled = MH_EnableHook(vtable[spec.index]);
        if (enabled != MH_OK && enabled != MH_ERROR_ENABLED)
        {
            Log(std::string("MH_EnableHook failed for deferred ") + spec.name + ": " + MH_StatusToString(enabled));
            return false;
        }
    }
    return true;
}

HRESULT STDMETHODCALLTYPE CreateDeferredContextHook(ID3D11Device* device, UINT flags, ID3D11DeviceContext** context)
{
    const HRESULT result = g_originalCreateDeferredContext(device, flags, context);
    if (SUCCEEDED(result) && context && *context)
    {
        shadow::HookContext(*context);
        pshadow::HookContext(*context);
        aoprobe::HookContext(*context);
        reflect::HookContext(*context);
        prof::HookContext(*context);
        if (!g_deviceReady)
            return result;
        const bool hooked = HookContext(*context);
        static uint32_t loggedContexts = 0;
        if (hooked && loggedContexts++ < 8)
            Log("D3D11 deferred context created and hooked.");
    }
    return result;
}

// Hotkeys are polled on their own thread with edge detection on the key-down bit. The previous
// GetAsyncKeyState(...) & 1 check relied on the process-wide "pressed since last call" bit, which any
// other caller in the process consumes, so presses were silently lost.
void LogToggleState(const char* what)
{
    std::ostringstream text;
    text << what << " -> DLAA " << g_dlaaEnabled.load()
         << (g_dlaaEnabled.load() ? "" : g_effectsWithoutDlaa.load() ? " (game TAA, effects on)" : " (game TAA, effects off)")
         << ", jitter " << g_jitterEnabled.load() << ", split "
         << g_splitCommandLists.load() << ", full motion vectors " << g_fullMotionVectors.load()
         << ", jitter boundary " << BoundaryName();
    Log(text.str());
}

DWORD WINAPI HotkeyThread(void*)
{
    struct Key
    {
        int vk;
        const char* name;
        std::atomic_bool* flag;
        bool down = false;
    };
    Key keys[] = {
        { VK_F9, "F9 DLAA", &g_dlaaEnabled },
        { VK_F10, "F10 jitter", &g_jitterEnabled },
        { VK_F7, "F7 command list split", &g_splitCommandLists },
        { VK_F8, "F8 full motion vectors", &g_fullMotionVectors },
    };
    bool boundaryKeyDown = false;
    for (;;)
    {
        Sleep(25);
        DWORD foregroundProcess = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
        const bool focused = foregroundProcess == GetCurrentProcessId() && !menu::IsOpen();
        const bool boundaryDown = focused && (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
        if (boundaryDown && !boundaryKeyDown)
        {
            g_jitterBoundary = (g_jitterBoundary.load() + 1) % 3;
            g_resetDlaa = true;
            LogToggleState("F6 jitter boundary");
        }
        boundaryKeyDown = boundaryDown;
        for (auto& key : keys)
        {
            const bool down = focused && (GetAsyncKeyState(key.vk) & 0x8000) != 0;
            if (down && !key.down)
            {
                if (key.flag == &g_dlaaEnabled && !g_streamlineReady)
                {
                    key.down = down;
                    Log(g_streamlineSkipped
                        ? "F9: DLAA was off at launch, so Streamline is not loaded; set [DLAA] Enabled=1 and restart."
                        : "F9: no Streamline/DLSS on this device; DLAA stays off.");
                    continue;
                }
                key.flag->store(!key.flag->load());
                if (!g_jitterEnabled.load())
                {
                    g_jitterX = 0.0f;
                    g_jitterY = 0.0f;
                }
                g_resetDlaa = true;
                LogToggleState(key.name);
            }
            key.down = down;
        }
    }
}

bool ConstantSnapshot(ID3D11Buffer* buffer, void* out, size_t bytes); // defined below
bool SceneCameraPosition(float out[3]); // defined below

// Streamline / DLSS setup for this device. false = no DLAA this session (the D3D hooks are installed anyway).
bool InitializeDlss(ID3D11Device* device)
{
    const sl::Result setDevice = g_sl.setD3DDevice(device);
    if (!CheckResult(setDevice, "slSetD3DDevice"))
        return false;

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapterDesc{};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) ||
        FAILED(dxgiDevice->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&adapterDesc)))
    {
        Log("Could not identify the D3D11 adapter; DLAA disabled.");
        return false;
    }
    sl::AdapterInfo adapterInfo{};
    adapterInfo.deviceLUID = reinterpret_cast<uint8_t*>(&adapterDesc.AdapterLuid);
    adapterInfo.deviceLUIDSizeInBytes = sizeof(adapterDesc.AdapterLuid);
    if (!CheckResult(g_sl.isFeatureSupported(sl::kFeatureDLSS, adapterInfo), "slIsFeatureSupported"))
        return false;
    sl::FeatureRequirements requirements{};
    if (!CheckResult(g_sl.getFeatureRequirements(sl::kFeatureDLSS, requirements), "slGetFeatureRequirements") ||
        !(requirements.flags & sl::FeatureRequirementFlags::eD3D11Supported))
    {
        Log("Streamline DLSS does not report D3D11 support; DLAA disabled.");
        return false;
    }

    bool loaded = true;
    loaded &= CheckResult(g_sl.getFeatureFunction(sl::kFeatureDLSS, "slDLSSSetOptions",
        reinterpret_cast<void*&>(g_sl.dlssSetOptions)), "slGetFeatureFunction(slDLSSSetOptions)");
    loaded &= CheckResult(g_sl.getFeatureFunction(sl::kFeatureDLSS, "slDLSSGetOptimalSettings",
        reinterpret_cast<void*&>(g_sl.dlssGetOptimalSettings)), "slGetFeatureFunction(slDLSSGetOptimalSettings)");
    return loaded && g_sl.dlssSetOptions && g_sl.dlssGetOptimalSettings;
}

// The D3D11 hooks (game TAA point, effects, new TAA) on every GPU; DLSS only where Streamline initialised.
// [TAA] Before 2026-11-23 this returned false without Streamline, so nothing but the shadow hooks ran on AMD/Intel.
bool InitializeDevice(ID3D11Device* device, ID3D11DeviceContext* context)
{
    if (!device || !context)
        return false;
    if (g_deviceReady)
        return device == g_device.Get();
    if (g_root.empty())
        g_root = ModuleDirectory();
    if (g_streamlineReady && !InitializeDlss(device))
    {
        g_streamlineReady = false;
        Log("DLSS is not available on this device: DLAA off for this session (game TAA / new TAA only).");
    }
    if (!g_streamlineReady)
    {
        if (g_dlaaEnabled.exchange(false))
            Log("No Streamline/DLSS: [DLAA] Enabled forced to 0; F9 does nothing.");
    }

    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
    {
        Log(std::string("MH_Initialize failed: ") + MH_StatusToString(initialized));
        return false;
    }
    void** deviceVtable = *reinterpret_cast<void***>(device);
    taa::HookDevice(device);
    aoprobe::Configure(&Log, &ConstantSnapshot);
    reflect::Configure(g_root.empty() ? ModuleDirectory() : g_root, &Log, &ConstantSnapshot, &SceneCameraPosition);
    reflect::HookDevice(device);
    reflect::HookContext(context);
    if (aoprobe::HookDevice(device, context))
        aoprobe::HookContext(context);
    if (!HookFunction(deviceVtable[15], &CreatePixelShaderHook,
            reinterpret_cast<void**>(&g_originalCreatePixelShader), "CreatePixelShader") ||
        !HookFunction(deviceVtable[27], &CreateDeferredContextHook,
            reinterpret_cast<void**>(&g_originalCreateDeferredContext), "CreateDeferredContext") ||
        !HookContext(context))
        return false;

    g_device = device;
    g_context = context;
    g_deviceReady = true;
    if (HANDLE thread = CreateThread(nullptr, 0, &HotkeyThread, nullptr, 0, nullptr))
        CloseHandle(thread);
    LogToggleState("Hotkeys ready: F9 DLAA, F10 jitter, F7 split, F8 full motion vectors");
    Log("D3D11 hooks installed; waiting for the TAA resolve pass.");
    return true;
}

bool SceneCameraPosition(float out[3])
{
    for (size_t i = 0; i < 3; ++i)
        out[i] = g_sceneCameraPosition[i].load();
    return g_hasPreviousCamera;
}

bool ConstantSnapshot(ID3D11Buffer* buffer, void* out, size_t bytes)
{
    return g_constantStore.Read(buffer, out, bytes);
}

void InstallShadowHooks(ID3D11Device* device, ID3D11DeviceContext* context)
{
    std::lock_guard lock(g_initMutex);
    static bool installed = false;
    if (installed || !device || !context)
        return;
    installed = true;
    if (g_root.empty())
        g_root = ModuleDirectory();
    shadow::Configure(g_root, &Log);
    sssr::Configure(g_root, &Log);
    rc::Configure(g_root, &Log);
    lights::Configure(g_root, &Log, &SceneCameraPosition);
    pshadow::Configure(g_root, &Log, &SceneCameraPosition, &ConstantSnapshot);
    suncache::Configure(g_root, &Log, &ConstantSnapshot);
    ao::Configure(g_root, &Log, &AoProjection);
    vol::Configure(g_root, &Log, &ConstantSnapshot);
    pcss::Configure(g_root, &Log);
    prof::Configure(g_root, &Log);
    prof::HookDevice(device, context);
    tonemap::Configure(g_root, &Log, &ConstantSnapshot);
    playerlit::Configure(g_root, &Log, &ConstantSnapshot, &SceneCameraPosition);
    dbgvars::Configure(g_root, &Log); // [DebugVars] dsr_lights.ini: QLOC m_dbg variables (GIEnvLightMode)
    gloss::Configure(g_root, &Log);   // [Gloss] dsr_lights.ini: live metal roughness multiplier (PS b4)
    skin::Configure(g_root, &Log);    // [Skin] dsr_lights.ini: skin subsurface scattering (PS b5)
    wet::Configure(g_root, &Log);     // [Wetness] dsr_lights.ini: map-wide wet / dry surfaces (PS b6)
    dof::Configure(g_root, &Log, &ConstantSnapshot);
    taa::Configure(g_root, &Log); // [TAA] dsr_taa.ini (writes the default file when missing)
    foliage::Configure(g_root, &Log, &ConstantSnapshot); // [Foliage] registers its menu tool window
    menu::Configure(g_root, &Log); // [menu] after the modules read their inis (restart-notice baseline)
    mapdetect::Configure(g_root, &Log); // [maps] current map -> per-map profiles (menu::SetCurrentMap)
    menu::SetWriteListener([](const wchar_t* file, const wchar_t* section, const wchar_t*) { // [menu] End-key reload
        if (_wcsicmp(file, L"dsr_rc.ini") == 0 && _wcsicmp(section, L"RCMerge") == 0)
            rcmerge::RequestReload();
        if (_wcsicmp(file, L"dsr_rc.ini") == 0 && _wcsicmp(section, L"AO") == 0)
            ao::RequestReload();
        if (_wcsicmp(file, L"dsr_taa.ini") == 0)
            taa::RequestReload();
    });
    if (lights::Enabled())
    {
        lights::HookDevice(device, context);
        if (!g_deviceReady)
            Log("[lights] DLAA device path is not active: draw and buffer-write counts will stay at 0 "
                "(captures still work).");
    }
    foliage::HookDevice(device, lights::Enabled()); // lights' CreateBuffer hook forwards when it exists
    pshadow::HookDevice(device, context);
    if (pshadow::Enabled() && !g_deviceReady)
        Log("[pshadow] DLAA device path is not active: the Map/Unmap/draw hooks point shadows need are missing.");
    if (!shadow::HookDevice(device) || !shadow::HookContext(context))
        return;
    if (!g_originalCreateDeferredContext)
    {
        void** deviceVtable = *reinterpret_cast<void***>(device);
        HookFunction(deviceVtable[27], &CreateDeferredContextHook,
            reinterpret_cast<void**>(&g_originalCreateDeferredContext), "CreateDeferredContext (shadow)");
    }
}

bool UpgradeInterface(void** baseInterface)
{
    if (!baseInterface || !*baseInterface || !g_streamlineReady)
        return false;
    if (!g_upgradeSwapchain)
    {
        static bool logged = false;
        if (!logged) { Log("UpgradeSwapchain=0: leaving the DXGI factory/swapchain unwrapped (no Streamline present proxy)."); logged = true; }
        return false;
    }
    const sl::Result result = g_sl.upgradeInterface(baseInterface);
    if (result != sl::Result::eOk)
    {
        Log("slUpgradeInterface failed with result " + std::to_string(static_cast<int>(result)) +
            "; Streamline frame hooks may be incomplete.");
        return false;
    }
    return true;
}

using CreateSwapChainFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*,
    IDXGISwapChain**);
using CreateSwapChainForHwndFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND,
    const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using CreateSwapChainForCoreWindowFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, IUnknown*,
    const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*, IDXGISwapChain1**);
CreateSwapChainFn g_originalCreateSwapChain = nullptr;
CreateSwapChainForHwndFn g_originalCreateSwapChainForHwnd = nullptr;
CreateSwapChainForCoreWindowFn g_originalCreateSwapChainForCoreWindow = nullptr;
std::mutex g_factoryHookMutex;
std::unordered_set<void*> g_hookedFactories;

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
PresentFn g_originalPresent = nullptr;
Present1Fn g_originalPresent1 = nullptr;
std::unordered_set<void*> g_hookedSwapchainVtables;

void OnPresent(const char* which, UINT syncInterval, UINT flags)
{
    static uint32_t logged = 0;
    static UINT lastSync = UINT_MAX;
    static UINT lastFlags = UINT_MAX;
    if (logged < 5 || ((syncInterval != lastSync || flags != lastFlags) && logged < 40))
    {
        ++logged;
        Log(std::string(which) + ": SyncInterval " + std::to_string(syncInterval) + ", flags 0x" +
            [&] { std::ostringstream t; t << std::hex << flags; return t.str(); }() +
            (syncInterval == 0 ? " (no vsync: tearing possible)" : ""));
    }
    lastSync = syncInterval;
    lastFlags = flags;
    if ((flags & DXGI_PRESENT_TEST) == 0)
    {
        lights::OnPresent();
        pshadow::OnPresent();
        suncache::OnPresent(g_context.Get());
        aoprobe::OnPresent();
        reflect::OnPresent();
        vol::OnPresent();
        pcss::OnPresent();
        tonemap::OnPresent(g_context.Get());
        playerlit::OnPresent();
        dbgvars::OnPresent();
        gloss::OnPresent();
        skin::OnPresent();
        wet::OnPresent();
        dof::OnPresent(g_context.Get());
        prof::OnPresent(g_context.Get());
        foliage::OnPresent();
    }
    if ((flags & DXGI_PRESENT_TEST) == 0)
        taa::OnPresent();
    if ((flags & DXGI_PRESENT_TEST) == 0 && g_jitterBoundary.load() == kBoundaryPresent && JitterActive())
        AdvanceJitterEpoch();
}

// The game presents with SyncInterval 0. Without DLAA its frame limiter happens to keep the flip out of
// view; DLAA's extra frame time moves it into the visible scanout as a horizontal tear. ForceVsync waits
// for vertical blank instead.
void ApplyForcedVsync(UINT& syncInterval, UINT& flags)
{
    if (!g_forceVsync || (flags & DXGI_PRESENT_TEST) || syncInterval != 0)
        return;
    syncInterval = 1;
    flags &= ~DXGI_PRESENT_ALLOW_TEARING; // not allowed with a non-zero sync interval
    static bool logged = false;
    if (!logged) { Log("ForceVsync=1: presenting with SyncInterval 1 (game asked for 0)."); logged = true; }
}

HRESULT STDMETHODCALLTYPE PresentHook(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags)
{
    OnPresent("Present", syncInterval, flags);
    if ((flags & DXGI_PRESENT_TEST) == 0)
    {
        sssr::OnPresent(swapChain);
        mapdetect::Tick(); // [maps] may queue a per-map profile for menu::OnPresent
        menu::OnPresent(swapChain); // [menu] drawn last, into the back buffer about to be presented
    }
    ApplyForcedVsync(syncInterval, flags);
    const menu::PresentNesting menuNesting; // [menu] a nested Present does not draw the menu again
    const HRESULT result = g_originalPresent(swapChain, syncInterval, flags);
    if ((flags & DXGI_PRESENT_TEST) == 0)
        prof::OnPresented();
    return result;
}

HRESULT STDMETHODCALLTYPE Present1Hook(IDXGISwapChain1* swapChain, UINT syncInterval, UINT flags,
    const DXGI_PRESENT_PARAMETERS* parameters)
{
    OnPresent("Present1", syncInterval, flags);
    if ((flags & DXGI_PRESENT_TEST) == 0)
    {
        sssr::OnPresent(swapChain);
        mapdetect::Tick(); // [maps] may queue a per-map profile for menu::OnPresent
        menu::OnPresent(swapChain); // [menu] drawn last, into the back buffer about to be presented
    }
    ApplyForcedVsync(syncInterval, flags);
    const menu::PresentNesting menuNesting; // [menu] a nested Present does not draw the menu again
    const HRESULT result = g_originalPresent1(swapChain, syncInterval, flags, parameters);
    if ((flags & DXGI_PRESENT_TEST) == 0)
        prof::OnPresented();
    return result;
}

void HookPresent(IDXGISwapChain* swapChain)
{
    if (!swapChain)
        return;
    std::lock_guard lock(g_initMutex);
    void** vtable = *reinterpret_cast<void***>(swapChain);
    if (!g_hookedSwapchainVtables.insert(vtable).second)
        return;
    // [TAA] Without Streamline nothing else has initialised MinHook yet at this point (the swapchain comes before
    // InitializeDevice in D3D11CreateDeviceAndSwapChain).
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        Log(std::string("MH_Initialize failed (Present hook): ") + MH_StatusToString(initialized));
    bool ok = HookFunction(vtable[8], &PresentHook, reinterpret_cast<void**>(&g_originalPresent),
        "IDXGISwapChain::Present");
    ComPtr<IDXGISwapChain1> swapChain1;
    if (ok && SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain1))))
        ok = HookFunction(vtable[22], &Present1Hook, reinterpret_cast<void**>(&g_originalPresent1),
            "IDXGISwapChain1::Present1");
    g_presentHooked = ok;
    Log(ok ? "Present hooked: jitter can advance on the frame boundary." : "Present hook failed; jitter advances at TAA record.");
}

HRESULT STDMETHODCALLTYPE CreateSwapChainHook(IDXGIFactory* factory, IUnknown* device,
    DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** swapChain)
{
    const HRESULT result = g_originalCreateSwapChain(factory, device, desc, swapChain);
    if (SUCCEEDED(result) && swapChain && *swapChain && UpgradeInterface(reinterpret_cast<void**>(swapChain)))
        Log("Streamline swapchain interface installed from factory CreateSwapChain.");
    if (SUCCEEDED(result) && swapChain && *swapChain)
        HookPresent(*swapChain);
    return result;
}

HRESULT STDMETHODCALLTYPE CreateSwapChainForHwndHook(IDXGIFactory2* factory, IUnknown* device, HWND window,
    const DXGI_SWAP_CHAIN_DESC1* desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreenDesc,
    IDXGIOutput* restrictToOutput, IDXGISwapChain1** swapChain)
{
    const HRESULT result = g_originalCreateSwapChainForHwnd(factory, device, window, desc, fullscreenDesc,
        restrictToOutput, swapChain);
    if (SUCCEEDED(result) && swapChain && *swapChain && UpgradeInterface(reinterpret_cast<void**>(swapChain)))
        Log("Streamline swapchain interface installed from factory CreateSwapChainForHwnd.");
    if (SUCCEEDED(result) && swapChain && *swapChain)
        HookPresent(*swapChain);
    return result;
}

HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindowHook(IDXGIFactory2* factory, IUnknown* device,
    IUnknown* window, const DXGI_SWAP_CHAIN_DESC1* desc, IDXGIOutput* restrictToOutput,
    IDXGISwapChain1** swapChain)
{
    const HRESULT result = g_originalCreateSwapChainForCoreWindow(factory, device, window, desc, restrictToOutput,
        swapChain);
    if (SUCCEEDED(result) && swapChain && *swapChain && UpgradeInterface(reinterpret_cast<void**>(swapChain)))
        Log("Streamline swapchain interface installed from factory CreateSwapChainForCoreWindow.");
    if (SUCCEEDED(result) && swapChain && *swapChain)
        HookPresent(*swapChain);
    return result;
}

bool HookFactory(IDXGIFactory* factory)
{
    if (!factory)
        return false;
    std::lock_guard lock(g_factoryHookMutex);
    void** vtable = *reinterpret_cast<void***>(factory);
    if (g_hookedFactories.contains(vtable))
        return true;
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    if (!HookFunction(vtable[10], &CreateSwapChainHook,
            reinterpret_cast<void**>(&g_originalCreateSwapChain), "IDXGIFactory::CreateSwapChain") ||
        !HookFunction(vtable[15], &CreateSwapChainForHwndHook,
            reinterpret_cast<void**>(&g_originalCreateSwapChainForHwnd), "IDXGIFactory2::CreateSwapChainForHwnd") ||
        !HookFunction(vtable[16], &CreateSwapChainForCoreWindowHook,
            reinterpret_cast<void**>(&g_originalCreateSwapChainForCoreWindow),
            "IDXGIFactory2::CreateSwapChainForCoreWindow"))
        return false;
    g_hookedFactories.insert(vtable);
    Log("DXGI swapchain creation hooks installed.");
    return true;
}

std::string FeatureLevelName(D3D_FEATURE_LEVEL level)
{
    std::ostringstream text;
    text << ((level >> 12) & 0xf) << '_' << ((level >> 8) & 0xf);
    return text.str();
}

// The game's feature-level list with the higher D3D11 levels (up to MaxFeatureLevel) put in front.
// Empty when nothing would change.
std::vector<D3D_FEATURE_LEVEL> UpgradedFeatureLevels(const D3D_FEATURE_LEVEL* levels, UINT count)
{
    static constexpr D3D_FEATURE_LEVEL kDefault[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1};
    static constexpr D3D_FEATURE_LEVEL kHigher[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0,
        D3D_FEATURE_LEVEL_11_1};
    if (g_maxFeatureLevel <= 0)
        return {};
    std::vector<D3D_FEATURE_LEVEL> game = levels && count ? std::vector(levels, levels + count)
                                                           : std::vector(std::begin(kDefault), std::end(kDefault));
    const D3D_FEATURE_LEVEL gameMax = *std::max_element(game.begin(), game.end());
    std::vector<D3D_FEATURE_LEVEL> result;
    for (size_t i = 3 - g_maxFeatureLevel; i < std::size(kHigher); ++i)
        if (kHigher[i] > gameMax)
            result.push_back(kHigher[i]);
    if (result.empty())
        return {};
    result.insert(result.end(), game.begin(), game.end());
    return result;
}

// Calls create(levels, count) with the upgraded list first, then with the game's own list if that fails.
template<typename Create>
HRESULT CreateWithUpgradedFeatureLevel(const D3D_FEATURE_LEVEL* levels, UINT count, ID3D11Device** device,
    Create&& create)
{
    const std::vector<D3D_FEATURE_LEVEL> upgraded = UpgradedFeatureLevels(levels, count);
    if (!upgraded.empty())
    {
        const HRESULT result = create(upgraded.data(), static_cast<UINT>(upgraded.size()));
        if (SUCCEEDED(result))
        {
            if (device && *device)
                Log("D3D11 device feature level upgraded to " + FeatureLevelName((*device)->GetFeatureLevel()) +
                    " (game asked for up to " + FeatureLevelName(levels && count ?
                        *std::max_element(levels, levels + count) : D3D_FEATURE_LEVEL_11_0) + ").");
            return result;
        }
        std::ostringstream text;
        text << "D3D11 device creation with feature levels up to " << FeatureLevelName(upgraded.front())
             << " failed (0x" << std::hex << static_cast<unsigned>(result) << "); using the game's request.";
        Log(text.str());
    }
    const HRESULT result = create(levels, count);
    if (SUCCEEDED(result) && device && *device)
        Log("D3D11 device feature level " + FeatureLevelName((*device)->GetFeatureLevel()) + " (game's request).");
    return result;
}
}

extern "C" HRESULT WINAPI DSRDLAA_D3D11CreateDevice(
    IDXGIAdapter* adapter, D3D_DRIVER_TYPE driverType, HMODULE software, UINT flags,
    const D3D_FEATURE_LEVEL* featureLevels, UINT featureLevelCount, UINT sdkVersion,
    ID3D11Device** device, D3D_FEATURE_LEVEL* featureLevel, ID3D11DeviceContext** immediateContext)
{
    static const auto function = reinterpret_cast<decltype(&D3D11CreateDevice)>(
        GetProcAddress(LoadSystemLibrary(L"d3d11.dll"), "D3D11CreateDevice"));
    if (!function)
        return E_FAIL;
    EnsureStreamline(); // loads the config too; the device hooks install with or without Streamline
    const HRESULT result = CreateWithUpgradedFeatureLevel(featureLevels, featureLevelCount, device,
        [&](const D3D_FEATURE_LEVEL* levels, UINT count) {
            return function(adapter, driverType, software, flags, levels, count, sdkVersion, device, featureLevel,
                immediateContext);
        });
    if (SUCCEEDED(result) && device && *device && immediateContext && *immediateContext) // [TAA] Streamline or not
        InitializeDevice(*device, *immediateContext);
    if (SUCCEEDED(result) && device && *device && immediateContext && *immediateContext)
        InstallShadowHooks(*device, *immediateContext);
    return result;
}

extern "C" HRESULT WINAPI DSRDLAA_D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter* adapter, D3D_DRIVER_TYPE driverType, HMODULE software, UINT flags,
    const D3D_FEATURE_LEVEL* featureLevels, UINT featureLevelCount, UINT sdkVersion,
    const DXGI_SWAP_CHAIN_DESC* swapChainDesc, IDXGISwapChain** swapChain,
    ID3D11Device** device, D3D_FEATURE_LEVEL* featureLevel, ID3D11DeviceContext** immediateContext)
{
    static const auto function = reinterpret_cast<decltype(&D3D11CreateDeviceAndSwapChain)>(
        GetProcAddress(LoadSystemLibrary(L"d3d11.dll"), "D3D11CreateDeviceAndSwapChain"));
    if (!function)
        return E_FAIL;
    const bool useStreamline = EnsureStreamline();
    const HRESULT result = CreateWithUpgradedFeatureLevel(featureLevels, featureLevelCount, device,
        [&](const D3D_FEATURE_LEVEL* levels, UINT count) {
            return function(adapter, driverType, software, flags, levels, count, sdkVersion, swapChainDesc,
                swapChain, device, featureLevel, immediateContext);
        });
    if (useStreamline && SUCCEEDED(result) && swapChain && *swapChain &&
        UpgradeInterface(reinterpret_cast<void**>(swapChain)))
        Log("Streamline swapchain interface installed.");
    if (SUCCEEDED(result) && swapChain && *swapChain)
        HookPresent(*swapChain);
    if (SUCCEEDED(result) && device && *device && immediateContext && *immediateContext) // [TAA] Streamline or not
        InitializeDevice(*device, *immediateContext);
    if (SUCCEEDED(result) && device && *device && immediateContext && *immediateContext)
        InstallShadowHooks(*device, *immediateContext);
    return result;
}

namespace
{
template<typename T>
HRESULT CreateFactory(const char* name, T&& invoke)
{
    static const auto function = reinterpret_cast<T>(GetProcAddress(LoadSystemLibrary(L"dxgi.dll"), name));
    if (!function)
        return E_FAIL;
    EnsureStreamline();
    return invoke(function);
}
}

extern "C" HRESULT WINAPI DSRDLAA_CreateDXGIFactory(REFIID riid, void** factory)
{
    using Fn = HRESULT(WINAPI*)(REFIID, void**);
    static const auto function = reinterpret_cast<Fn>(GetProcAddress(LoadSystemLibrary(L"dxgi.dll"), "CreateDXGIFactory"));
    if (!function)
        return E_FAIL;
    const bool useStreamline = EnsureStreamline();
    const HRESULT result = function(riid, factory);
    if (SUCCEEDED(result) && factory && *factory)
    {
        // [TAA] the swapchain hooks (Present: ini reloads, jitter boundary, menu) are needed without Streamline too.
        HookFactory(static_cast<IDXGIFactory*>(*factory));
        if (useStreamline)
            UpgradeInterface(factory);
    }
    return result;
}

extern "C" HRESULT WINAPI DSRDLAA_CreateDXGIFactory1(REFIID riid, void** factory)
{
    using Fn = HRESULT(WINAPI*)(REFIID, void**);
    static const auto function = reinterpret_cast<Fn>(GetProcAddress(LoadSystemLibrary(L"dxgi.dll"), "CreateDXGIFactory1"));
    if (!function)
        return E_FAIL;
    const bool useStreamline = EnsureStreamline();
    const HRESULT result = function(riid, factory);
    if (SUCCEEDED(result) && factory && *factory)
    {
        // [TAA] the swapchain hooks (Present: ini reloads, jitter boundary, menu) are needed without Streamline too.
        HookFactory(static_cast<IDXGIFactory*>(*factory));
        if (useStreamline)
            UpgradeInterface(factory);
    }
    return result;
}

extern "C" HRESULT WINAPI DSRDLAA_CreateDXGIFactory2(UINT flags, REFIID riid, void** factory)
{
    using Fn = HRESULT(WINAPI*)(UINT, REFIID, void**);
    static const auto function = reinterpret_cast<Fn>(GetProcAddress(LoadSystemLibrary(L"dxgi.dll"), "CreateDXGIFactory2"));
    if (!function)
        return E_FAIL;
    const bool useStreamline = EnsureStreamline();
    const HRESULT result = function(flags, riid, factory);
    if (SUCCEEDED(result) && factory && *factory)
    {
        // [TAA] the swapchain hooks (Present: ini reloads, jitter boundary, menu) are needed without Streamline too.
        HookFactory(static_cast<IDXGIFactory*>(*factory));
        if (useStreamline)
            UpgradeInterface(factory);
    }
    return result;
}

extern "C" HRESULT WINAPI DSRDLAA_DXGIGetDebugInterface1(UINT flags, REFIID riid, void** debug)
{
    using Fn = HRESULT(WINAPI*)(UINT, REFIID, void**);
    static const auto function = reinterpret_cast<Fn>(GetProcAddress(LoadSystemLibrary(L"dxgi.dll"), "DXGIGetDebugInterface1"));
    if (!function)
        return E_FAIL;
    EnsureStreamline();
    return function(flags, riid, debug);
}
