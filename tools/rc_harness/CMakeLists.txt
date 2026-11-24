# Offline D3D11 test harness for the Split Radiance Cascades shaders (shaders/rc/).
# Standalone project; it is NOT part of the top-level DSRDLAA build. Build:
#   cmake -S tools/rc_harness -B tools/rc_harness/build -G "Visual Studio 17 2022" -A x64
#   cmake --build tools/rc_harness/build --config Release
cmake_minimum_required(VERSION 3.24)
project(RcHarness LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "rc_harness requires 64-bit Windows")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(rc_harness
    src/main.cpp
    src/gpu.cpp
    src/scene.cpp
    src/rc_contract.cpp
    src/suite_mirror.cpp
    src/suite_parity.cpp
    src/suite_fixture.cpp
    src/suite_probes.cpp
    src/suite_touch.cpp
    src/tracer.cpp
    src/suite_tr_lights.cpp
    src/suite_tr_clipmap.cpp
    src/suite_tr_march.cpp
    src/suite_tr_screen.cpp
    src/suite_tr_deposit.cpp
    src/suite_tr_voxelize.cpp
    src/suite_tr_update.cpp
    src/suite_lifetime.cpp
    src/suite_merge.cpp
)
target_include_directories(rc_harness PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/../../include)
target_link_libraries(rc_harness PRIVATE d3d11 dxgi d3dcompiler)
target_compile_definitions(rc_harness PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    RC_HARNESS_DEFAULT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(rc_harness PRIVATE /W4 /permissive- /EHsc /utf-8)
set_target_properties(rc_harness PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_BINARY_DIR}/bin")
