// rc_harness: offline D3D11 validation of the Split Radiance Cascades shaders (shaders/rc/).
// Suite framework and D3D11 helpers shared by all suites.
#pragma once

#include <d3d11.h>
#include <d3dcommon.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace rch {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

// ---------------------------------------------------------------------------------------------------------------
// Options and paths
// ---------------------------------------------------------------------------------------------------------------
struct Options {
    fs::path root;            // tools/rc_harness (harness shaders live in root/shaders)
    fs::path rcShaderDir;     // dlaa-native/shaders/rc (the probe-core shaders under test)
    fs::path contractDoc;     // dlaa-native/docs/rc-contract.md
    bool forceWarp = false;
    D3D_FEATURE_LEVEL maxFeatureLevel = D3D_FEATURE_LEVEL_11_0; // default 11_0 (8 CS UAVs), the DLL's conservative path
    bool allowSkip = false;   // exit 0 even if required suites SKIP (use before probe-core files land)
    bool verbose = false;
    std::string filter;       // substring filter on suite names
};

// ---------------------------------------------------------------------------------------------------------------
// GPU
// ---------------------------------------------------------------------------------------------------------------
struct Define {
    std::string name, value;
};

class Gpu {
public:
    bool init(const Options& options);
    ID3D11Device* device() const { return m_device.Get(); }
    ID3D11DeviceContext* context() const { return m_context.Get(); }
    const std::string& adapterName() const { return m_adapter; }
    bool isWarp() const { return m_warp; }
    D3D_FEATURE_LEVEL featureLevel() const { return m_level; }
    UINT maxCsUavs() const { return m_level >= D3D_FEATURE_LEVEL_11_1 ? 64u : 8u; }

    // Compiles `file` (searched in includeDirs order) with cs_5_0 and D3DCOMPILE_OPTIMIZATION_LEVEL3, the flags the DLL
    // uses (+ /WX, as shaders/rc/compile.py). On failure returns null and fills `error` with the compiler output.
    // Any stage: compiles `entry` for `target` (vs_5_0, gs_5_0, ps_5_0, cs_5_0) with the same flags. Null on failure.
    ComPtr<ID3DBlob> compile(const fs::path& file, const char* entry, const char* target,
        const std::vector<Define>& defines, const std::vector<fs::path>& includeDirs, std::string& error) const;
    ComPtr<ID3D11ComputeShader> compileCs(const fs::path& file, const char* entry, const std::vector<Define>& defines,
        const std::vector<fs::path>& includeDirs, std::string& error, ComPtr<ID3DBlob>* bytecode = nullptr) const;

    // Buffers. Raw = ByteAddressBuffer / RWByteAddressBuffer (R32_TYPELESS views).
    ComPtr<ID3D11Buffer> rawBuffer(uint32_t bytes, const void* init = nullptr, bool uav = true, UINT extraMisc = 0) const;
    ComPtr<ID3D11Buffer> structuredBuffer(uint32_t stride, uint32_t count, const void* init = nullptr, bool uav = true) const;
    ComPtr<ID3D11Buffer> typedBuffer(DXGI_FORMAT format, uint32_t elementBytes, uint32_t count, const void* init = nullptr,
        bool uav = true) const;
    ComPtr<ID3D11Buffer> constantBuffer(uint32_t bytes, const void* init) const;
    void updateConstants(ID3D11Buffer* buffer, const void* data, uint32_t bytes) const;
    ComPtr<ID3D11UnorderedAccessView> rawUav(ID3D11Buffer* buffer, uint32_t firstWord = 0, uint32_t words = 0) const;
    ComPtr<ID3D11ShaderResourceView> rawSrv(ID3D11Buffer* buffer) const;
    ComPtr<ID3D11UnorderedAccessView> structuredUav(ID3D11Buffer* buffer) const;
    ComPtr<ID3D11ShaderResourceView> structuredSrv(ID3D11Buffer* buffer) const;
    ComPtr<ID3D11UnorderedAccessView> typedUav(ID3D11Buffer* buffer, DXGI_FORMAT format, uint32_t count) const;
    ComPtr<ID3D11ShaderResourceView> typedSrv(ID3D11Buffer* buffer, DXGI_FORMAT format, uint32_t count) const;

    // 2D textures. `depth` creates the DLL-style depth: R32_TYPELESS with DEPTH_STENCIL bind (D32_FLOAT) read
    // through an R32_FLOAT SRV.
    struct Texture {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11UnorderedAccessView> uav;
    };
    Texture texture2d(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t rowBytes, const void* init,
        bool uav = false) const;
    Texture depthTexture(uint32_t width, uint32_t height, const float* init) const;
    // D24S8 depth as the game binds it: R24G8_TYPELESS (D24_UNORM_S8_UINT) read through R24_UNORM_X8_TYPELESS.
    // init: packed words, depth in the low 24 bits.
    Texture depthTexture24(uint32_t width, uint32_t height, const uint32_t* init) const;

    // Copies a buffer/texture to a staging resource and returns its bytes (tightly packed rows for textures).
    std::vector<uint8_t> readBuffer(ID3D11Buffer* buffer) const;
    std::vector<uint8_t> readTexture(ID3D11Texture2D* texture, uint32_t pixelBytes) const;

    // Binds and dispatches one compute pass; unbinds everything afterwards.
    void dispatch(ID3D11ComputeShader* shader, const std::vector<ID3D11Buffer*>& cbs,
        const std::vector<ID3D11ShaderResourceView*>& srvs, const std::vector<ID3D11UnorderedAccessView*>& uavs,
        uint32_t x, uint32_t y = 1, uint32_t z = 1) const;
    void dispatchIndirect(ID3D11ComputeShader* shader, const std::vector<ID3D11Buffer*>& cbs,
        const std::vector<ID3D11ShaderResourceView*>& srvs, const std::vector<ID3D11UnorderedAccessView*>& uavs,
        ID3D11Buffer* args, uint32_t offset) const;
    void clearUav(ID3D11UnorderedAccessView* uav, uint32_t value) const;
    void finish() const; // waits for the GPU (event query)

private:
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    std::string m_adapter;
    bool m_warp = false;
    D3D_FEATURE_LEVEL m_level = D3D_FEATURE_LEVEL_11_0;
};

// ---------------------------------------------------------------------------------------------------------------
// Suites
// ---------------------------------------------------------------------------------------------------------------
enum class Status { Pass, Fail, Skip, Todo };

class Context {
public:
    Context(const Options& options, Gpu* gpu) : options(options), gpu(gpu) {}
    const Options& options;
    Gpu* gpu; // null when no device could be created

    // Records one check. `what` describes the property that must hold.
    bool check(bool ok, const std::string& what);
    // Counts `count` checks at once (exhaustive loops); `failures` of them failed. Prints the first failure detail.
    bool checkMany(uint32_t count, uint32_t failures, const std::string& what, const std::string& firstFailure = {});
    void skip(const std::string& reason);
    void todo(const std::string& reason);
    void note(const std::string& text) const;

    uint32_t passed = 0, failed = 0;
    bool skipped = false, todoed = false;
    std::string reason;
};

struct Suite {
    std::string name;
    std::string description;
    bool required;   // a SKIP of a required suite makes the run fail unless --allow-skip
    bool needsGpu;
    std::function<void(Context&)> run;
};

std::vector<Suite>& registry();
struct Register {
    Register(Suite suite) { registry().push_back(std::move(suite)); }
};

// Shader search dirs: rcShaderDir first (so harness test shaders include the real probe-core files), then the harness
// shader directory.
std::vector<fs::path> shaderDirs(const Options& options);
fs::path harnessShader(const Options& options, const char* name);
bool rcFileExists(const Options& options, const char* name);

std::string hex(uint32_t v);
std::string featureLevelName(D3D_FEATURE_LEVEL level);

} // namespace rch
