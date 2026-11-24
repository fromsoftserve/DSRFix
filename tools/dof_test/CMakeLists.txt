cmake_minimum_required(VERSION 3.24)
project(dof_test LANGUAGES CXX)
# Offline check of the depth-of-field substitutes (shaders/dof/*.hlsl, committed bytecode in shaders/dof/generated)
# against the shipped DSR programs and the CPU model in include/dof_model.h. Standalone: not part of the DLL build.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(DOF_TEST_SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../dsrr shader mod/drawparam_compare/shaders/dsr/FRPG_Filter_DX11"
    CACHE PATH "folder with the shipped FRPG_Fil_Dof*.fpo / .vpo")
add_executable(dof_test dof_test.cpp)
target_include_directories(dof_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../shaders" "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_link_libraries(dof_test PRIVATE d3d11 dxgi dxguid)
target_compile_definitions(dof_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    DOF_TEST_SHADER_DIR="${DOF_TEST_SHADER_DIR}")
target_compile_options(dof_test PRIVATE /W4 /permissive- /EHsc)
