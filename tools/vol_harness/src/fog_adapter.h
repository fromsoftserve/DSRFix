// vol_harness: bindings to the implementer's shaders (shaders/vol/*.hlsl), compiled from disk at run time.
#pragma once

#include "common.h"
#include "gpu.h"

namespace vh
{
// shaders/vol/vol_common.hlsl through a test kernel; empty source = not landed.
std::string VolCommonPath();
bool VolCommonPresent();
// Runs `count` items of op through the vol_common test kernel. in: 2 float4 per item; returns 2 float4 per item.
struct KernelParams
{
    float grid[4]{};     // gridZ, zNear, zFar, -
    float viewRow[4]{};
    float eye[4]{};
    float splits[4]{};
    float mtx[64]{};
    float clamp[16]{};
    float hist[16]{};
};
std::vector<float> RunCommonKernel(int op, const std::vector<float>& in, const KernelParams& p, ID3D11ShaderResourceView* vol = nullptr);

void FogSuiteFroxel();    // suite 3 GPU part
void FogInjectPositions(); // suite 3: CSInject sample positions (froxel centre <-> world, jitter)
void FogSuiteComposite(); // suite 4
void FogSuiteTemporal();  // suite 5
void FogSuiteRobust();    // suite 6
void FogBench();          // suite 7
}
