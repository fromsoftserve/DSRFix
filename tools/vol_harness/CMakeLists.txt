# Offline D3D11 validation harness for the volumetrics passes (docs/vol-contract.md, shaders/vol/).
# Standalone project; NOT part of the DLL build. Build:
#   cmake -S tools/vol_harness -B tools/vol_harness/build -G "Visual Studio 17 2022" -A x64
#   cmake --build tools/vol_harness/build --config Release
#   tools/vol_harness/build/bin/vol_harness.exe [--bench] [--warp] [--suite N]
# Shaders are compiled at run time from the implementer's files (src/vol_probe.cpp kGate0, shaders/vol/*.hlsl).
cmake_minimum_required(VERSION 3.24)
project(VolHarness LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "vol_harness requires 64-bit Windows")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB VOL_HARNESS_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
add_executable(vol_harness ${VOL_HARNESS_SOURCES})
target_include_directories(vol_harness PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/../../include ${CMAKE_CURRENT_SOURCE_DIR}/../../shaders)
# The implementer's fog module, compiled in unchanged (end-to-end tests through vol::fog::Evaluate).
set(VOL_FOG_CPP "${CMAKE_CURRENT_SOURCE_DIR}/../../src/vol_fog.cpp")
if(EXISTS "${VOL_FOG_CPP}")
    target_sources(vol_harness PRIVATE "${VOL_FOG_CPP}")
    target_compile_definitions(vol_harness PRIVATE VOL_HAVE_FOG_CPP)
    set_source_files_properties("${VOL_FOG_CPP}" PROPERTIES COMPILE_OPTIONS "/W3")
endif()
target_link_libraries(vol_harness PRIVATE d3d11 dxgi d3dcompiler)
target_compile_definitions(vol_harness PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    VOL_HARNESS_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(vol_harness PRIVATE /W4 /permissive- /EHsc /utf-8)
set_target_properties(vol_harness PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_BINARY_DIR}/bin")
