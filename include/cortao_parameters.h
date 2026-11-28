// CORTAO Reference Implementation v1.0.3 (adapted for DSRFix / DX11)
//
// MIT License
//
// Copyright (c) 2026 Daniel Isheden
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#pragma once

#include <cmath>
#include <cstdint>

namespace cortao
{

struct ConfigurationParameters
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipCount = 1;
    uint32_t randomSeed = 0;

    bool flipY = true;
    bool isPerspective = true;
    float projectionMatrix[4][4] = {};
    float inverseProjectionMatrix[4][4] = {};
    float nearPlane = 0.05f;
    float farPlane = 3100.0f;

    float maxRadius = 1.5f;
    float maxScreenspaceRadiusHeightRatio = 0.2f;
    float mipBias = -4.0f;
    float maxSlopeCompensation = 4.0f;
    float backfaceThreshold = 0.5f;
    float backfaceBoost = 0.0f;

    // Filter parameters
    float filterDepthSensitivity = 512.0f;
    float filterNormalSensitivity = 128.0f;
};

struct PrepassParameters
{
    uint32_t packedResolution;
    float depthScale;
    float depthOffset;
    uint32_t randomSeed;

    uint32_t mipCount;
    uint32_t _padding0;
    uint32_t _padding1;
    uint32_t _padding2;
};
static_assert(sizeof(PrepassParameters) == 32, "CORTAOPrepassParameters layout");

struct MainPassParameters
{
    uint32_t packedResolution;
    uint32_t randomSeed;
    float normalBias;
    float radius;

    float unprojectParamsX;
    float unprojectParamsY;
    float unprojectParamsZ;
    float unprojectParamsW;

    float projectionParamsX;
    float projectionParamsY;
    float projectionParamsZ;
    float projectionParamsW;

    float maxApparentCircleRadiusCoefficient;
    float mipBias;
    float inverseMaxSlopeCompensation;
    float backfaceThreshold;

    float backfaceBoost;
    uint32_t _padding0;
    uint32_t _padding1;
    uint32_t _padding2;
};
static_assert(sizeof(MainPassParameters) == 80, "CORTAOMainPassParameters layout");

struct FilterPassParameters
{
    uint32_t packedResolution;
    float depthSensitivity;
    float normalSensitivity;
    uint32_t _padding0;
};
static_assert(sizeof(FilterPassParameters) == 16, "CORTAOFilterPassParameters layout");

inline void PopulatePrepassParameters(const ConfigurationParameters& configuration, PrepassParameters* parameters)
{
    parameters->packedResolution = configuration.width | (configuration.height << 16u);

    const float nearPlane = configuration.nearPlane;
    const float farPlane = configuration.farPlane;
    if (configuration.isPerspective)
    {
        if (std::isinf(nearPlane))
        {
            // Infinite near plane (reverse depth)
            parameters->depthScale = 1.0f / farPlane;
            parameters->depthOffset = 0.0f;
        }
        else if (std::isinf(farPlane))
        {
            // Infinite far plane
            parameters->depthScale = -1.0f / nearPlane;
            parameters->depthOffset = 1.0f / nearPlane;
        }
        else
        {
            // Standard finite near and far planes (reverse depth also supported)
            parameters->depthScale = (nearPlane - farPlane) / (nearPlane * farPlane);
            parameters->depthOffset = 1.0f / nearPlane;
        }
    }
    else
    {
        parameters->depthScale = farPlane - nearPlane;
        parameters->depthOffset = nearPlane;
    }

    parameters->randomSeed = configuration.randomSeed;
    parameters->mipCount = configuration.mipCount;
    parameters->_padding0 = 0;
    parameters->_padding1 = 0;
    parameters->_padding2 = 0;
}

inline void PopulateMainPassParameters(const ConfigurationParameters& configuration, MainPassParameters* parameters)
{
    const float projX = configuration.projectionMatrix[0][0];
    const float projY = configuration.projectionMatrix[1][1];
    const float projOffsetX = configuration.projectionMatrix[2][0];
    const float projOffsetY = configuration.projectionMatrix[2][1];

    const float invX = configuration.inverseProjectionMatrix[0][0];
    const float invY = configuration.inverseProjectionMatrix[1][1];
    const float invOffsetX = configuration.inverseProjectionMatrix[3][0];
    const float invOffsetY = configuration.inverseProjectionMatrix[3][1];

    parameters->packedResolution = configuration.width | (configuration.height << 16u);
    parameters->randomSeed = configuration.randomSeed;
    parameters->normalBias = invX / float(configuration.width) * std::sqrt(2.0f);
    parameters->radius = configuration.maxRadius;

    if (configuration.flipY)
    {
        parameters->unprojectParamsX = +2.0f * invX;
        parameters->unprojectParamsY = -2.0f * invY;
        parameters->unprojectParamsZ = -invX + invOffsetX;
        parameters->unprojectParamsW = +invY + invOffsetY;

        parameters->projectionParamsX = +0.5f * projX;
        parameters->projectionParamsY = -0.5f * projY;
        parameters->projectionParamsZ = -0.5f + 0.5f * projOffsetX;
        parameters->projectionParamsW = -0.5f - 0.5f * projOffsetY;
    }
    else
    {
        parameters->unprojectParamsX = +2.0f * invX;
        parameters->unprojectParamsY = +2.0f * invY;
        parameters->unprojectParamsZ = -invX + invOffsetX;
        parameters->unprojectParamsW = -invY + invOffsetY;

        parameters->projectionParamsX = +0.5f * projX;
        parameters->projectionParamsY = +0.5f * projY;
        parameters->projectionParamsZ = -0.5f + 0.5f * projOffsetX;
        parameters->projectionParamsW = -0.5f + 0.5f * projOffsetY;
    }

    const float maxApparentCircleRadius = invY * configuration.maxScreenspaceRadiusHeightRatio * 2.0f;
    parameters->maxApparentCircleRadiusCoefficient =
        maxApparentCircleRadius / std::sqrt(maxApparentCircleRadius * maxApparentCircleRadius + 1.0f);
    parameters->mipBias = std::log2(projY * float(configuration.height) * 0.5f) + configuration.mipBias;
    parameters->inverseMaxSlopeCompensation = 1.0f / configuration.maxSlopeCompensation;
    parameters->backfaceThreshold = configuration.backfaceThreshold;
    parameters->backfaceBoost = configuration.backfaceBoost;
    parameters->_padding0 = 0;
    parameters->_padding1 = 0;
    parameters->_padding2 = 0;
}

inline void PopulateFilterPassParameters(const ConfigurationParameters& configuration, FilterPassParameters* parameters)
{
    parameters->packedResolution = configuration.width | (configuration.height << 16u);
    parameters->depthSensitivity = configuration.filterDepthSensitivity;
    parameters->normalSensitivity = configuration.filterNormalSensitivity;
    parameters->_padding0 = 0;
}

} // namespace cortao
