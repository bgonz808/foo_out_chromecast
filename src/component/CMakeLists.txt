# The foobar2000 component (foo_out_chromecast.dll): glue between the SDK and foc_core.

set(FOC_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file(version.h.in "${FOC_GENERATED_DIR}/foc_version.h" @ONLY)
configure_file(version.rc.in "${FOC_GENERATED_DIR}/version.rc" @ONLY)

add_library(foo_out_chromecast SHARED
  # (A file of core/diagnostics, built into the DLL itself and not the core library: it
  # replaces operator new, which takes only from an object the link is given directly.)
  ${PROJECT_SOURCE_DIR}/src/core/diagnostics/own_heap.cpp
  ${PROJECT_SOURCE_DIR}/src/core/diagnostics/resource_sampler.cpp
  ${PROJECT_SOURCE_DIR}/src/core/diagnostics/own_heap.h
  component.cpp
  cover_art.cpp
  cover_art.h
  device_directory.cpp
  device_directory.h
  device_volume.cpp
  device_volume.h
  output_chromecast.cpp
  pages/charts.h
  video/compose/cast_composer.cpp
  video/compose/cast_composer.h
  video/compose/cast_tap.cpp
  video/compose/cast_tap.h
  video/compose/layout_painter.cpp
  video/compose/layout_painter.h
  video/compose/seek_watch.cpp
  video/compose/seek_watch.h
  video/copy_graphics.cpp
  video/copy_graphics.h
  video/host/copy_reads.cpp
  video/host/copy_reads.h
  video/visualizers/visualizer_choices.cpp
  video/visualizers/visualizer_choices.h
  video/visualizers/waveform_bar.cpp
  video/visualizers/waveform_bar.h
  video/host/stand_in_playlists.h
  video/layout/band_clock.cpp
  video/layout/band_clock.h
  video/layout/band_worker.cpp
  video/layout/band_worker.h
  video/layout/case_style.cpp
  video/layout/case_style.h
  video/layout/cover_style.h
  video/layout/cover_store.cpp
  video/layout/cover_store.h
  video/layout/cover_worker.cpp
  video/layout/cover_worker.h
  video/layout/flat_style.cpp
  video/layout/flat_style.h
  video/layout/layout_c.cpp
  video/layout/layout_c.h
  video/layout/layout_choice.cpp
  video/layout/layout_choice.h
  video/layout/layout_font.cpp
  video/layout/layout_font.h
  video/layout/layout_feed.cpp
  video/layout/layout_feed.h
  video/layout/release_watch.cpp
  video/layout/release_watch.h
  video/layout/text_layer.cpp
  video/layout/text_layer.h
  video/layout_colours.cpp
  video/picture_test.cpp
  video/capture/d2d_target_proxy.cpp
  video/capture/d2d_target_proxy.h
  video/capture/gl_interop.cpp
  video/capture/gl_interop.h
  video/capture/gl_readback.cpp
  video/capture/gl_readback.h
  video/pacing/copy_time.cpp
  video/pacing/copy_time.h
  video/pacing/display_pacer.cpp
  video/pacing/display_pacer.h
  video/safety/visualizer_guard.cpp
  video/safety/visualizer_guard.h
  video/layout_colours.h
  pages/chromecast_page.cpp
  pages/codec_page.cpp
  pages/visualizers_page.cpp
  pages/controls.h
  pages/layout_page.cpp
  pages/live_page.cpp
  pages/live_page.h
  pages/page_ids.h
  pages/render_page.cpp
  pages/resources_page.cpp
  pages/script_dialog.cpp
  pages/script_dialog.h
  pages/video_page.cpp
  restart/bridge.cpp
  restart/bridge.h
  restart/restart_report.cpp
  restart/restart_report.h
  restart/resume.cpp
  restart/startup_stages.cpp
  restart/startup_stages.h
  session/session_keeper.cpp
  session/session_keeper.h
  settings.cpp
  settings.h
  status.cpp
  status.h
  video/video_board.cpp
  video/video_board.h
  video/osd/stats_osd.cpp
  video/osd/stats_osd.h
  video/picture_keeper.cpp
  video/picture_keeper.h
  video/video_pipeline.cpp
  video/video_pipeline.h
  video/preview/place_overlay.cpp
  video/preview/place_overlay.h
  video/preview/preview_picture.cpp
  video/preview/preview_picture.h
  video/preview/ui_cost.h
  video/video_preview.cpp
  video/video_settings.h
  video/start_report.cpp
  video/vis_host.cpp
  video/vis_host.h
  "${FOC_GENERATED_DIR}/version.rc")

target_include_directories(foo_out_chromecast PRIVATE "${FOC_GENERATED_DIR}")

# Layout C's jewel cases' shaders (video/layout/case_shaders.hlsl), compiled as the NV12
# conversion's are (src/core/CMakeLists.txt): with the pinned Windows SDK's fxc into headers of
# bytecode beside theirs - nothing is compiled when the component runs. Shader model 4.
set(FOC_CASE_FXC "${FOC_WINSDK_DIR}/bin/${FOC_WINSDK_VERSION}/x64/fxc.exe")
set(FOC_CASE_SHADER_DIR "${CMAKE_BINARY_DIR}/shaders")
set(FOC_CASE_HLSL "${CMAKE_CURRENT_SOURCE_DIR}/video/layout/case_shaders.hlsl")
set(FOC_CASE_SHADERS)
foreach(_shader "case_vs;vs_4_0;kCaseVertexShader" "case_ps;ps_4_0;kCasePixelShader" "lid_ps;ps_4_0;kLidShader"
                "place_vs;vs_4_0;kPlaceShader" "tile4_ps;ps_4_0;kTile4Shader" "tile1_ps;ps_4_0;kTile1Shader"
                "shadow_ps;ps_4_0;kShadowShader" "shades_ps;ps_4_0;kShadesShader" "glow_ps;ps_4_0;kGlowShader"
                "cover_vs;vs_4_0;kCoverShader" "near_ps;ps_4_0;kNearShader"
                "lit_ps;ps_4_0;kLitShader")
  list(GET _shader 0 _entry)
  list(GET _shader 1 _profile)
  list(GET _shader 2 _name)
  set(_out "${FOC_CASE_SHADER_DIR}/jewel_${_entry}.h")
  add_custom_command(
    OUTPUT "${_out}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FOC_CASE_SHADER_DIR}"
    COMMAND "${FOC_CASE_FXC}" /nologo /T ${_profile} /E ${_entry} /O3 /Qstrip_reflect /Qstrip_debug /Qstrip_priv
            /Vn ${_name} /Fh "${_out}" "${FOC_CASE_HLSL}"
    DEPENDS "${FOC_CASE_HLSL}"
    COMMENT "fxc: jewel case ${_entry} shader"
    VERBATIM)
  list(APPEND FOC_CASE_SHADERS "${_out}")
endforeach()
target_sources(foo_out_chromecast PRIVATE ${FOC_CASE_SHADERS} "${FOC_CASE_HLSL}")
add_custom_target(foc_component_shaders DEPENDS ${FOC_CASE_SHADERS})
add_dependencies(foc_generated foc_component_shaders)
set_source_files_properties("${FOC_CASE_HLSL}" PROPERTIES HEADER_FILE_ONLY TRUE)
target_include_directories(foo_out_chromecast PRIVATE "${FOC_CASE_SHADER_DIR}")
# d2d1, dwrite, windowscodecs: the preview is drawn with Direct2D, as the cast picture will be.
# comdlg32: the font dialog (Render > Layout > Font).
target_link_libraries(foo_out_chromecast PRIVATE foc_core fb2k::client fb2k::sdk fb2k::pfc d2d1 dwrite windowscodecs dwmapi uxtheme d3d11 dxgi dxguid dcomp winmm comdlg32)
if(FOC_COMPILER_IS_CLANG_CL)
  # foobar2000 services are reference-counted and destroyed through the SDK's own
  # most-derived wrapper (service_impl_t), never through a base pointer, so their
  # destructors are non-virtual by design.
  target_compile_options(foo_out_chromecast PRIVATE -Wno-non-virtual-dtor)
endif()

foc_precompile(foo_out_chromecast
  <WinSock2.h> <WS2tcpip.h> <Windows.h> <d2d1_1.h> <d3d11.h> <dwrite.h> <dxgi.h> <wrl/client.h>
  <SDK/foobar2000.h> <SDK/configStore.h> <SDK/abort_callback_impl.h>
  <algorithm> <array> <atomic> <charconv> <chrono> <cmath> <complex> <condition_variable> <cstddef> <cstdint> <deque>
  <filesystem> <format> <functional> <limits> <memory> <mutex> <numbers> <optional> <span> <string> <string_view>
  <thread> <utility> <vector>)

foc_first_party(foo_out_chromecast)
foc_harden(foo_out_chromecast)
foc_reproducible_pdb(foo_out_chromecast)
