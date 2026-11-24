cmake_minimum_required(VERSION 3.24)
project(tonemap_test LANGUAGES CXX)
# Offline check of the ColAdj substitute (shaders/tonemap/coladj.hlsl, committed bytecode in shaders/tonemap/generated):
# Curve=0 path bit-exact against the shipped FRPG_Fil_HDR_PBL_ColAdj program on hardware and WARP, GT7 path against
# the CPU reference in include/gt7.h, plus the GT7-vs-vanilla tone curve table. Standalone: not part of the DLL build.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
add_executable(tonemap_test main.cpp)
target_include_directories(tonemap_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders" "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_link_libraries(tonemap_test PRIVATE d3d11 dxgi d3dcompiler dxguid)
target_compile_definitions(tonemap_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    TONEMAP_TEST_VANILLA_FPO="${CMAKE_CURRENT_SOURCE_DIR}/../../../analysis/shaders/FRPG_Fil_HDR_PBL_ColAdj.fpo")
target_compile_options(tonemap_test PRIVATE /W4 /permissive- /EHsc)

# [Bloom] Mode=1 programs (bright.hlsl, bloomblur.hlsl, coladj.hlsl PTDE_BLOOM) vs the shipped programs / CPU models.
add_executable(bloom_test bloom_test.cpp)
target_include_directories(bloom_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders" "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_link_libraries(bloom_test PRIVATE d3d11 dxgi d3dcompiler dxguid)
target_compile_definitions(bloom_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    BLOOM_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../analysis/shaders")
target_compile_options(bloom_test PRIVATE /W4 /permissive- /EHsc)
# [AutoExposure] sliders (include/autoexp_model.h) vs the shipped CalcAdaptedLum_PBL / HDR_PBL_ColAdj programs.
add_executable(autoexp_test autoexp_test.cpp)
target_include_directories(autoexp_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_link_libraries(autoexp_test PRIVATE d3d11 dxgi d3dcompiler dxguid)
target_compile_definitions(autoexp_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    AUTOEXP_TEST_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../analysis/shaders")
target_compile_options(autoexp_test PRIVATE /W4 /permissive- /EHsc)