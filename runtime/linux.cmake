# Native Linux build (docs/linux_plan.md), included from CMakeLists.txt. Clang 18+, x86-64.
# Step 2 (headless boot): core runtime only; window, renderer, audio, input, overlay, prompts,
# updater and Steam shortcut come from src/platform/linux_stubs.cpp until they are ported.
file(GLOB SCDA_PPC_SOURCES "${GENERATED}/ppc_recomp.*.cpp")
add_library(scda_ppc STATIC ${SCDA_PPC_SOURCES} "${GENERATED}/ppc_func_mapping.cpp")
target_include_directories(scda_ppc PUBLIC "${GENERATED}" "${XENON_ROOT}/thirdparty/simde")
target_precompile_headers(scda_ppc PRIVATE "${GENERATED}/ppc_recomp_shared.h")
target_compile_options(scda_ppc PRIVATE -Wno-unused-label -Wno-unused-variable)

set(SCDA_LINUX_SOURCES
    src/main.cpp
    src/title.cpp
    src/loader.cpp
    src/watchdog.cpp
    src/import_stub.cpp
    src/video.cpp
    src/pm4.cpp
    src/command_processor.cpp
    src/interrupts.cpp
    src/xma.cpp
    src/travel_trace.cpp
    src/memory.cpp
    src/module.cpp
    src/thread_context.cpp
    src/xam.cpp
    src/achievements.cpp
    src/content.cpp
    src/launch.cpp
    src/guest_time.cpp
    src/gpu/shader_cache.cpp
    src/gpu/draw.cpp
    src/gpu/draw_state.cpp
    src/settings.cpp
    src/imports.cpp
    src/net.cpp
    src/fs.cpp
    src/kernel.cpp
    src/imports_stubs.cpp
    src/audio.cpp
    src/input.cpp
    src/pad.cpp
    src/keybinds.cpp
    src/fov.cpp
    src/timeline.cpp
    src/gpu/shader_compiler.cpp
    src/gpu/xenos/shader_recompiler.cpp
    src/gpu/xenos/shader_recompiler_raw.cpp
    src/gpu/xenos/translate.cpp
    src/host_window.cpp
    src/overlay.cpp
    src/prompts.cpp
    src/platform/gdiplus_lite.cpp
    src/gpu/d3d11_renderer.cpp
    src/gpu/scene_motion.cpp
    src/audio_trace.cpp
    src/idle_sleep.cpp
    src/menu_hooks.cpp
    src/magma_font.cpp
    src/localization.cpp
    ${SCDA_FONT_SOURCES}
    src/wait_trace.cpp
    src/xma_xaudio.cpp
    src/platform/win32_compat.cpp
    src/platform/linux_stubs.cpp)
# Dear ImGui (thirdparty/imgui, MIT): the F1 menu, SDL3 platform + DX11 renderer backends (DX11 through DXVK).
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/imgui")
add_library(scda_imgui STATIC "${IMGUI_DIR}/imgui.cpp" "${IMGUI_DIR}/imgui_draw.cpp" "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp" "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp" "${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp")
target_include_directories(scda_imgui PUBLIC "${IMGUI_DIR}" "$ENV{HOME}/deps/prefix/include" "$ENV{HOME}/deps/prefix/include/dxvk")
target_compile_options(scda_imgui PRIVATE -w)
add_executable(scda ${SCDA_LINUX_SOURCES})
# Built deps (docs/linux_plan.md): SDL3, DXVK native, vkd3d-shader under SCDA_LINUX_DEPS.
set(SCDA_LINUX_DEPS "$ENV{HOME}/deps/prefix" CACHE PATH "prefix holding SDL3, DXVK native and vkd3d")
target_include_directories(scda PRIVATE include src src/platform/linux_include "${SCDA_LINUX_DEPS}/include" "${XENON_ROOT}/thirdparty/fmt/include" "${SCDA_LINUX_DEPS}/include/vkd3d" "${SCDA_LINUX_DEPS}/include/dxvk")
target_link_directories(scda PRIVATE "${SCDA_LINUX_DEPS}/lib")
target_link_directories(scda PRIVATE "${SCDA_LINUX_DEPS}/lib/x86_64-linux-gnu")
target_link_libraries(scda PRIVATE scda_ppc scda_imgui scda_xma vkd3d-shader dxvk_d3d11 dxvk_dxgi SDL3 pthread dl)
set_target_properties(scda PROPERTIES BUILD_RPATH "${SCDA_LINUX_DEPS}/lib;${SCDA_LINUX_DEPS}/lib/x86_64-linux-gnu")
target_compile_definitions(scda PRIVATE SCDA_EXPECTED_IMAGE_SHA256="${SCDA_EXPECTED_IMAGE_SHA256}"
    FMT_HEADER_ONLY SCDA_HAVE_SDL3 SCDA_VERSION="${PROJECT_VERSION}" SCDA_UPDATE_REPO="${SCDA_UPDATE_REPO}"
    SCDA_UPDATE_FORGE_REPO="${SCDA_UPDATE_FORGE_REPO}")
