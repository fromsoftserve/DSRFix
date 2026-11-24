cmake_minimum_required(VERSION 3.24)
project(rc_merge_test LANGUAGES CXX)
# Offline fixture for the Split RC merge / bake / gather / pack passes (docs/rc-merge.md "Offline fixture").
# Standalone: not part of the DLL build. Tests the committed bytecode in shaders/rc/generated/.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
add_executable(rc_merge_test main.cpp)
target_include_directories(rc_merge_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders")
target_link_libraries(rc_merge_test PRIVATE d3d11 dxgi)
target_compile_definitions(rc_merge_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(rc_merge_test PRIVATE /W4 /permissive- /EHsc)
# Lit-shader composite runtime check (bit-exact vanilla fallback), see composite_test.cpp
add_executable(composite_test composite_test.cpp)
target_link_libraries(composite_test PRIVATE d3d11 d3dcompiler dxguid)
target_compile_definitions(composite_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(composite_test PRIVATE /W4 /permissive- /EHsc)
# PCSS sun-shadow checks (maths harness of shaders/pcss/pcss.hlsl + patched-program fallbacks), see pcss_test.cpp
add_executable(pcss_test pcss_test.cpp ../../src/pcss.cpp)
target_include_directories(pcss_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_link_libraries(pcss_test PRIVATE d3d11 d3dcompiler dxguid)
target_compile_definitions(pcss_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(pcss_test PRIVATE /W4 /permissive- /EHsc)
