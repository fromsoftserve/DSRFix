cmake_minimum_required(VERSION 3.24)
project(DSRFIX LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "DSRFIX requires 64-bit Windows")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin")

add_subdirectory(third_party/MinHook)

add_library(dsrfix SHARED
    src/core.cpp
    src/d3d11_state.cpp
    src/shadow_scale.cpp
    src/light_recon.cpp
    src/point_shadow.cpp
    src/ao_probe.cpp
    src/ao.cpp
    src/sssr.cpp
    src/sssr_ffx.cpp
    src/rc.cpp
    src/reflect_recon.cpp
    src/reflect_scale.cpp
    src/reflect_clip.cpp
    src/pcss.cpp
    src/tonemap.cpp
    src/dof.cpp
    src/prof.cpp
    src/frametime.cpp
    src/bonfire.cpp
    src/sun_cache.cpp
    src/sun_cache_passes.cpp
    src/taa.cpp
    src/map_detect.cpp
    src/sun_dir.cpp
    src/cas.cpp
    src/playerlit.cpp
    src/dbgvars.cpp
    src/gloss.cpp
    src/skin.cpp
    src/wet.cpp
    src/foliage.cpp
    src/dsrfix.def
)
# Split RC stage files (rc_trace.cpp, rc_voxel.cpp, rc_merge.cpp, ...) are picked up automatically.
file(GLOB DSR_RC_STAGES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/rc_*.cpp")
target_sources(dsrfix PRIVATE ${DSR_RC_STAGES})
file(GLOB DSR_VOL_STAGES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/vol*.cpp")  # volumetrics (docs/vol-*.md)
target_sources(dsrfix PRIVATE ${DSR_VOL_STAGES})
target_include_directories(dsrfix PRIVATE
    include
    shaders
    shaders/sssr
    third_party/FidelityFX-SDK/sdk/src/components/sssr
)
target_link_libraries(dsrfix PRIVATE
    minhook
    d3d11
    dxgi
    crypt32
    wintrust
    d3dcompiler
    gdi32
)
target_compile_definitions(dsrfix PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(dsrfix PRIVATE /W4 /permissive- /EHsc)

# --- In-game settings menu (include/menu.h, src/menu/) ---------------------------------------------------
# Dear ImGui 1.92.9b (extern/imgui, unmodified) as its own static library at the default warning level.
add_library(imgui_menu STATIC
    extern/imgui/imgui.cpp
    extern/imgui/imgui_demo.cpp
    extern/imgui/imgui_draw.cpp
    extern/imgui/imgui_tables.cpp
    extern/imgui/imgui_widgets.cpp
    extern/imgui/backends/imgui_impl_dx11.cpp
    extern/imgui/backends/imgui_impl_win32.cpp
)
target_include_directories(imgui_menu PUBLIC extern/imgui extern/imgui/backends)
target_compile_definitions(imgui_menu PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_IMPL_WIN32_DISABLE_GAMEPAD
    PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(imgui_menu PUBLIC d3d11 d3dcompiler dxgi)
# Lane 1's catalog when it exists, else the stub test catalog.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/menu/menu_catalog.cpp")
    set(DSR_MENU_CATALOG src/menu/menu_catalog.cpp)
else()
    set(DSR_MENU_CATALOG src/menu/menu_catalog_stub.cpp)
endif()
target_sources(dsrfix PRIVATE src/menu/menu_overlay.cpp ${DSR_MENU_CATALOG})
target_link_libraries(dsrfix PRIVATE imgui_menu dxguid)
# Map detection offline test (not part of ALL): cmake --build ... --target map_detect_test
add_executable(map_detect_test EXCLUDE_FROM_ALL tools/map_detect_test/test.cpp src/map_detect.cpp)
target_include_directories(map_detect_test PRIVATE include)
target_link_libraries(map_detect_test PRIVATE minhook)
target_compile_definitions(map_detect_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(map_detect_test PRIVATE /W4 /permissive- /EHsc)
# Offline harness (not part of ALL): cmake --build ... --target menu_harness
add_executable(menu_harness EXCLUDE_FROM_ALL
    tools/menu_harness/harness.cpp
    src/menu/menu_overlay.cpp
    src/menu/menu_catalog_stub.cpp
    src/d3d11_state.cpp
)
target_include_directories(menu_harness PRIVATE include)
target_link_libraries(menu_harness PRIVATE imgui_menu minhook d3d11 dxgi dxguid windowscodecs ole32)
target_compile_definitions(menu_harness PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(menu_harness PRIVATE /W4 /permissive- /EHsc)
# Same harness, smoke mode against lane 1's real catalog (browses every category, checks nothing is written).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/menu/menu_catalog.cpp")
    add_executable(menu_harness_real EXCLUDE_FROM_ALL
        tools/menu_harness/harness.cpp
        src/menu/menu_overlay.cpp
        src/menu/menu_catalog.cpp
        src/d3d11_state.cpp
    )
    target_include_directories(menu_harness_real PRIVATE include)
    target_link_libraries(menu_harness_real PRIVATE imgui_menu minhook d3d11 dxgi dxguid windowscodecs ole32)
    target_compile_definitions(menu_harness_real PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN MENU_HARNESS_REAL_CATALOG)
    target_compile_options(menu_harness_real PRIVATE /W4 /permissive- /EHsc)
endif()
# Far-cascade cache offline test (not part of ALL): cmake --build ... --target suncache_test; run with "warp" too.
add_executable(suncache_test EXCLUDE_FROM_ALL
    tools/suncache_test/suncache_test.cpp
    src/sun_cache_passes.cpp
)
target_include_directories(suncache_test PRIVATE include)
# System libraries by file name ("d3d11" / "dxgi" alone are this project's proxy DLL targets), and its own output
# folder so the proxy d3d11.dll in bin/Release is not loaded.
target_link_libraries(suncache_test PRIVATE d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib)
set_target_properties(suncache_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/test")
# The module itself (src/sun_cache.cpp, unmodified) driven by a fake game on deferred contexts; the DLL hooks it
# needs are stubs in the test: suncache_sim <scratch dir> [warp]
add_executable(suncache_sim EXCLUDE_FROM_ALL
    tools/suncache_test/suncache_sim.cpp
    src/sun_cache.cpp
    src/sun_cache_passes.cpp
)
target_include_directories(suncache_sim PRIVATE include)
target_link_libraries(suncache_sim PRIVATE d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib)
target_compile_definitions(suncache_sim PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(suncache_sim PRIVATE /W4 /permissive- /EHsc)
set_target_properties(suncache_sim PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/test")
target_compile_definitions(suncache_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(suncache_test PRIVATE /W4 /permissive- /EHsc)
# Undead Burg 40-fps work (branch burg40), offline: replay budget logic, the sharded constant capture against the
# old single-mutex code, and SunTwoSidedFused depth equality: burg40_test [warp] [bench]
add_executable(burg40_test EXCLUDE_FROM_ALL tools/burg40_test/burg40_test.cpp)
target_include_directories(burg40_test PRIVATE include)
target_link_libraries(burg40_test PRIVATE d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib)
target_compile_definitions(burg40_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(burg40_test PRIVATE /W4 /permissive- /EHsc)
set_target_properties(burg40_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/test")
# Smoke test of the built DLL without the game: a stand-in that records a sun shadow pass on four threads through
# the proxy d3d11.dll (copy the DLLs next to it in a scratch folder, see the file header).
add_executable(burg40_fakegame EXCLUDE_FROM_ALL tools/burg40_test/fake_game.cpp)
target_link_libraries(burg40_fakegame PRIVATE d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib)
target_compile_definitions(burg40_fakegame PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(burg40_fakegame PRIVATE /W4 /permissive- /EHsc)
set_target_properties(burg40_fakegame PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/test")
# AMD FidelityFX CAS after the tonemap (branch taa-cas, docs/cas-integration.md), offline: CPU reference of
# ffx_cas.h, skip at Sharpness 0, live ini re-read, state restore, GPU ms at 1080p / 1440p: cas_test [warp]
add_executable(cas_test EXCLUDE_FROM_ALL tools/cas_test/cas_test.cpp src/cas.cpp src/d3d11_state.cpp)
target_include_directories(cas_test PRIVATE include shaders)
target_link_libraries(cas_test PRIVATE d3d11.lib dxgi.lib dxguid.lib)
target_compile_definitions(cas_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(cas_test PRIVATE /W4 /permissive- /EHsc)
set_target_properties(cas_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/test")
# The tonemap.cpp hook (bind flag -> DrawScope -> CAS) on a deferred context, real tonemap.cpp + cas.cpp: cas_hook_test [warp]
add_executable(cas_hook_test EXCLUDE_FROM_ALL tools/cas_test/cas_hook_test.cpp src/tonemap.cpp src/cas.cpp src/d3d11_state.cpp)
target_include_directories(cas_hook_test PRIVATE include shaders)
target_link_libraries(cas_hook_test PRIVATE d3d11.lib dxgi.lib dxguid.lib)
target_compile_definitions(cas_hook_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(cas_hook_test PRIVATE /W4 /permissive- /EHsc)
set_target_properties(cas_hook_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/test")
# LVF-AO v1 (docs/lvf-ao-port.md): WARP test of the shipped shaders + include/lvf_ao.h camera maths on a synthetic
# floor / wall / box scene: lvf_test [hw]   (exit 0 = pass)
add_executable(lvf_test EXCLUDE_FROM_ALL tools/lvf_test/lvf_test.cpp)
target_include_directories(lvf_test PRIVATE include shaders)
target_link_libraries(lvf_test PRIVATE d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib)
target_compile_definitions(lvf_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(lvf_test PRIVATE /W4 /permissive- /EHsc)
set_target_properties(lvf_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/test")
# TAA offline harnesses (docs/taa-contract.md 4.5): taa_harness [warp] (lane taa-resolve), taa_hosttest (lead: fake
# game + built DLL); exit code 0 = pass. CAS's cas_test / cas_hook_test are defined explicitly above.
foreach(taa_test IN ITEMS taa_harness taa_hosttest) # taa_hosttest: lead (fake game + built DLL)
    file(GLOB DSR_${taa_test}_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/${taa_test}/*.cpp")
    if(DSR_${taa_test}_SOURCES)
        add_executable(${taa_test} EXCLUDE_FROM_ALL ${DSR_${taa_test}_SOURCES})
        target_include_directories(${taa_test} PRIVATE include shaders "${CMAKE_CURRENT_SOURCE_DIR}/tools/${taa_test}")
        target_link_libraries(${taa_test} PRIVATE d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib)
        target_compile_definitions(${taa_test} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_options(${taa_test} PRIVATE /W4 /permissive- /EHsc)
        set_target_properties(${taa_test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/test")
    endif()
endforeach()
# --- end menu ----------------------------------------------------------------------------------------------

foreach(proxy IN ITEMS d3d11 dxgi)
    add_library(${proxy} SHARED "src/${proxy}_proxy.cpp" "src/${proxy}_proxy.def")
    target_include_directories(${proxy} PRIVATE include)
    target_compile_definitions(${proxy} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${proxy} PRIVATE /W4 /permissive- /EHsc)
    set_target_properties(${proxy} PROPERTIES PREFIX "")
endforeach()

