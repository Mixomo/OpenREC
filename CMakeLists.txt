cmake_minimum_required(VERSION 3.21)
project(OpenRec LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/imgui.cpp)
    message(FATAL_ERROR "Dear ImGui is missing. Run build.bat (it downloads it).")
endif()

set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)

add_executable(OpenRec WIN32
    src/main.cpp
    src/ui.cpp
    src/fluent.cpp
    src/controls.cpp
    src/selftest.cpp
    src/hw_caps.cpp
    src/config.cpp
    src/audio.cpp
    src/capture.cpp
    src/game_capture.cpp
    src/sensors.cpp
    src/telemetry.cpp
    src/video_encoder.cpp
    src/overlay.cpp
    src/compare.cpp
    src/layout_check.cpp
    src/input.cpp
    src/cursor.cpp
    src/screenshot.cpp
    src/media_types.cpp
    src/export.cpp
    src/gif.cpp
    src/ac3.cpp
    src/annexb.cpp
    src/mpeg_demux.cpp
    src/pawnio.cpp
    src/cpu_tune.cpp
    src/benchmark.cpp
    src/openrec.rc
    src/hdr_convert.cpp
    src/hevc_vui.cpp
    src/recorder.cpp
    src/remux.cpp
    src/trim_page.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)

# third_party/pawnio: the PawnIO modules openrec.rc embeds.
# The file is OpenREC.exe (the CMake target keeps its plain name).
set_target_properties(OpenRec PROPERTIES OUTPUT_NAME OpenREC)
target_include_directories(OpenRec PRIVATE src ${IMGUI_DIR} ${IMGUI_DIR}/backends ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pawnio)
target_compile_definitions(OpenRec PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)

if(MSVC)
    # /bigobj: C++/WinRT (Windows.Graphics.Capture) headers.
    target_compile_options(OpenRec PRIVATE /W4 /permissive- /utf-8 /bigobj /EHsc)
    # Static CRT: OpenRec.exe runs on machines without the VC++ redistributable.
    set_property(TARGET OpenRec PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Game capture: the Present hook loaded into games and the helper that loads it. Each build makes the
# pair for its own architecture (openrec-hook64.dll + openrec-inject64.exe, or ...32); `build.bat
# release` puts both pairs in each zip, so 32-bit and 64-bit games can both be hooked.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(GC_BITS 64)
else()
    set(GC_BITS 32)
endif()
# Microsoft Detours (MIT, third_party/detours): Direct3D 9's Present is detoured (per-device vtables).
add_library(detours STATIC third_party/detours/src/detours.cpp third_party/detours/src/disasm.cpp
            third_party/detours/src/modules.cpp)
target_include_directories(detours PUBLIC third_party/detours/src)
if(MSVC)
    target_compile_options(detours PRIVATE /W0)
    set_property(TARGET detours PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
add_library(openrec-hook SHARED hook/hook_common.cpp hook/hook_dxgi.cpp hook/hook_gl.cpp hook/hook_vk.cpp hook/hook_d3d9.cpp hook/hook.def)
set_target_properties(openrec-hook PROPERTIES OUTPUT_NAME openrec-hook${GC_BITS})
target_include_directories(openrec-hook PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vulkan-headers/include)
target_compile_definitions(openrec-hook PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(openrec-hook PRIVATE detours d3d11 dxgi dxguid user32)
add_executable(openrec-inject WIN32 hook/inject.cpp)
set_target_properties(openrec-inject PROPERTIES OUTPUT_NAME openrec-inject${GC_BITS})
target_compile_definitions(openrec-inject PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(openrec-inject PRIVATE shell32)
# Test game for game capture (not shipped): a borderless D3D9 / D3D10 / D3D11 / D3D12 / Vulkan / OpenGL window at a fixed frame rate
# that writes its frame number into the image (tools/gc_testgame.cpp).
add_executable(gc_testgame WIN32 tools/gc_testgame.cpp tools/gc_testgame_vkgl.cpp tools/gc_testgame_d3d9_10.cpp)
target_compile_definitions(gc_testgame PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(gc_testgame PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vulkan-headers/include)
target_link_libraries(gc_testgame PRIVATE d3d9 d3d10_1 d3d11 d3d12 d3dcompiler dxgi dxguid user32 shell32 winmm opengl32)
foreach(t openrec-hook openrec-inject gc_testgame)
    if(MSVC)
        target_compile_options(${t} PRIVATE /W4 /permissive- /utf-8 /EHsc)
        set_property(TARGET ${t} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
endforeach()
# Symbols for the hook (build folder only, not packaged): a dump of a game that hangs inside it can be read.
if(MSVC)
    target_compile_options(openrec-hook PRIVATE /Zi)
    target_link_options(openrec-hook PRIVATE /DEBUG /OPT:REF /OPT:ICF)
endif()
add_dependencies(OpenRec openrec-hook openrec-inject)

# aften.dll: the free AC-3 encoder (LGPL-2.1), loaded at run time when Windows has no Dolby Digital
# encoder. Kept a separate, replaceable DLL as the LGPL asks.
set(AFTEN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/aften)
if(EXISTS ${AFTEN_DIR}/libaften/a52enc.c)
    add_library(aften SHARED
        ${AFTEN_DIR}/libaften/a52enc.c
        ${AFTEN_DIR}/libaften/bitalloc.c
        ${AFTEN_DIR}/libaften/bitio.c
        ${AFTEN_DIR}/libaften/crc.c
        ${AFTEN_DIR}/libaften/dynrng.c
        ${AFTEN_DIR}/libaften/window.c
        ${AFTEN_DIR}/libaften/mdct.c
        ${AFTEN_DIR}/libaften/exponent.c
        ${AFTEN_DIR}/libaften/filter.c
        ${AFTEN_DIR}/libaften/util.c
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/aften-config/aften_nosimd.c)
    target_include_directories(aften PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/aften-config ${AFTEN_DIR} ${AFTEN_DIR}/libaften)
    target_compile_definitions(aften PRIVATE AFTEN_BUILD_LIBRARY HAVE_CONFIG_H _CRT_SECURE_NO_WARNINGS)
    set_target_properties(aften PROPERTIES OUTPUT_NAME aften)
    if(MSVC)
        target_compile_options(aften PRIVATE /W0 /O2)
        set_property(TARGET aften PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_dependencies(OpenRec aften)
    target_compile_definitions(OpenRec PRIVATE OPENREC_HAVE_AFTEN=1)
    target_include_directories(OpenRec PRIVATE ${AFTEN_DIR}/libaften)
endif()

target_link_libraries(OpenRec PRIVATE
    d3d11 dxgi d2d1 dwrite d3dcompiler mfplat mfreadwrite mfuuid mf
    ole32 oleaut32 uuid shell32 user32 gdi32 winmm ksuser strmiids
    windowsapp dwmapi dcomp pdh wbemuuid advapi32 mmdevapi comctl32
    avrt dxguid windowscodecs
)
