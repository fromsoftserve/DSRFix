cmake_minimum_required(VERSION 3.24)
project(taa_harness LANGUAGES CXX)
# Standalone build of tools/taa_harness for the resolve lane. The DLL repo's root CMakeLists (lead) adds the same
# target with a GLOB over tools/taa_harness/*.cpp; the shaders are compiled at run time from shaders/taa and
# tools/taa_harness, the shipped program is found under analysis/shaders (main checkout).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
add_executable(taa_harness taa_harness.cpp)
target_link_libraries(taa_harness PRIVATE d3d11 dxgi dxguid d3dcompiler)
target_compile_definitions(taa_harness PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(taa_harness PRIVATE /W4 /permissive- /EHsc)
