# Protocol core: discovery, Cast control channel, HTTP audio streaming.
# Pure Win32 + C++ standard library; no foobar2000 dependency, so it is usable from
# the unit tests and the cast_probe tool as well as from the component.
add_library(foc_core STATIC
  cast_message.cpp
  cast_message.h
  cast/device_levels.h
  cast/media_messages.cpp
  cast/media_messages.h
  cast_session.cpp
  cast_session.h
  discovery.cpp
  discovery.h
  dsp/fourier.cpp
  dsp/fourier.h
  dsp/fourier_lanes.h
  flac/encoder.cpp
  flac/encoder.h
  image_type.cpp
  image_type.h
  json.cpp
  devices/remembered.cpp
  json.h
  json/view.cpp
  json/view.h
  json/writer.cpp
  json/writer.h
  log.cpp
  log.h
  memory/buffer_pool.h
  memory/byte_ring.cpp
  memory/byte_ring.h
  memory/recent_peak.h
  memory/stack_arena.h
  net.cpp
  net.h
  rolling_counts.h
  rolling_series.h
  pcm_stream.cpp
  pcm_stream.h
  stream_server.cpp
  stream_server.h
  text/fixed_text.h
  attributes.h
  charts/chart_geometry.cpp
  charts/chart_geometry.h
  diagnostics/holdings.cpp
  diagnostics/moved_bytes.cpp
  diagnostics/moved_bytes.h
  diagnostics/own_threads.cpp
  diagnostics/own_threads.h
  diagnostics/holdings.h
  diagnostics/resource_ledger.cpp
  diagnostics/resource_ledger.h
  diagnostics/stream_log.cpp
  diagnostics/stream_log.h
  diagnostics/waste.cpp
  diagnostics/waste.h
  simd/simd.cpp
  simd/simd.h
  sound/adaptive_shed.cpp
  sound/adaptive_shed.h
  sound/bit_shed.cpp
  sound/bit_shed.h
  sound/shed.h
  sync.cpp
  sync.h
  thread_name.cpp
  thread_name.h
  tls_client.cpp
  tls_client.h
  trace.cpp
  trace.h
  timing/delays.cpp
  timing/delays.h
  timing/let_go_timer.cpp
  timing/life_stages.cpp
  timing/life_stages.h
  timing/restart_bridge.h
  timing/restart_timeline.cpp
  timing/restart_timeline.h
  timing/start_rules.h
  timing/start_timeline.cpp
  timing/start_timeline.h
  video/codec.h
  video/host/scroll_area.cpp
  video/host/scroll_area.h
  video/encode/encoder_catalog.cpp
  video/encode/encoder_catalog.h
  video/package/av_muxer.cpp
  video/package/av_muxer.h
  video/package/fmp4.cpp
  video/package/fmp4.h
  video/encode/frame_kind.cpp
  video/encode/frame_kind.h
  video/host/audio_window.cpp
  video/host/audio_window.h
  video/encode/encoder_feed.cpp
  video/encode/encoder_feed.h
  video/encode/video_encoder.cpp
  video/encode/video_encoder.h
  video/host/copy_names.cpp
  video/host/copy_names.h
  video/host/import_redirect.cpp
  video/host/import_redirect.h
  video/host/answer_watch.h
  video/host/draw_scale.h
  video/host/own_limit.h
  video/host/step_rules.h
  video/host/visualizer_defaults.h
  video/stats/visualizer_summary.h
  video/host/zip_names.h
  video/host/stepped_counter.h
  video/encode/level_limits.h
  video/encode/rate_guard.h
  video/encode/media_foundation.h
  video/encode/nv12.cpp
  video/encode/nv12.h
  video/gpu/canvas_card.cpp
  video/gpu/card_work.cpp
  video/gpu/card_work.h
  video/gpu/reference_copy.cpp
  video/gpu/reference_copy.h
  video/gpu/canvas_card.h
  video/gpu/gpu_nv12.cpp
  video/gpu/gpu_nv12.h
  video/gpu/shared_pictures.cpp
  video/gpu/shared_pictures.h
  video/layout/art_accent.cpp
  video/layout/art_accent.h
  video/layout/backdrop.cpp
  video/layout/cover_stack.cpp
  video/layout/cover_stack.h
  video/layout/fill_mask.cpp
  video/layout/fill_mask.h
  video/layout/backdrop.h
  video/layout/band_grid.h
  video/layout/box_parts.cpp
  video/layout/box_parts.h
  video/layout/case_light.h
  video/layout/case_motion.h
  video/layout/case_room.cpp
  video/layout/case_room.h
  video/layout/case_spacing.cpp
  video/layout/case_spacing.h
  video/layout/case_thickness.h
  video/layout/case_view.cpp
  video/layout/case_view.h
  video/layout/face_out.h
  video/layout/contrast.cpp
  video/layout/contrast.h
  video/layout/inlay.cpp
  video/layout/spine.cpp
  video/layout/inlay.h
  video/layout/jewel_case.cpp
  video/layout/jewel_case.h
  video/layout/litany.cpp
  video/layout/litany.h
  video/layout/release_runs.h
  video/layout/scrim_shape.cpp
  video/layout/scrim_shape.h
  video/layout/text_ground.cpp
  video/layout/text_ground.h
  video/layout/text_look.h
  video/route/inventory.cpp
  video/route/inventory.h
  video/route/route_plan.cpp
  video/route/route_plan.h
  video/stats/stage_timing.h
  video/stats/video_stats.h
  video/stream/frames_in_flight.h
  video/stream/picture_clock.cpp
  video/stream/picture_clock.h
  video/stream/stride_steps.h
  video/stream/video_frames.cpp
  video/stream/video_frames.h)

# The per-sample loops: sample conversion and FLAC encoding. Optimised for speed,
# unlike everything else (measured: 1.6 to 1.8 times slower at /O1). And the per-pixel
# ones: color conversion, and weighing the ground under the Timeline's text (2 times
# slower at /O1).
set(FOC_SPEED_SOURCES pcm_stream.cpp flac/encoder.cpp video/encode/nv12.cpp video/layout/text_ground.cpp)
set_source_files_properties(${FOC_SPEED_SOURCES} PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:/O2>")

target_include_directories(foc_core PUBLIC "${CMAKE_SOURCE_DIR}/src")

# The NV12 (and P010) conversion's shaders (video/gpu/nv12_shaders.hlsl), compiled with the pinned
# Windows SDK's fxc into headers of bytecode: nothing is compiled when the component
# runs. Shader model 4 (feature level 10 and up). The headers go outside src/ (not
# lint's: fxc writes them).
set(FOC_FXC "${FOC_WINSDK_DIR}/bin/${FOC_WINSDK_VERSION}/x64/fxc.exe")
if(NOT EXISTS "${FOC_FXC}")
  message(FATAL_ERROR "The Windows SDK's shader compiler is not at ${FOC_FXC}")
endif()
set(FOC_SHADER_DIR "${CMAKE_BINARY_DIR}/shaders")
set(FOC_NV12_HLSL "${CMAKE_CURRENT_SOURCE_DIR}/video/gpu/nv12_shaders.hlsl")
set(FOC_NV12_SHADERS)
foreach(_shader "cover;vs_4_0;kCoverShader" "brightness;ps_4_0;kBrightnessShader" "colour;ps_4_0;kColourShader"
                "brightness10;ps_4_0;kBrightness10Shader" "colour10;ps_4_0;kColour10Shader"
                "shrunk;ps_4_0;kShrunkShader")
  list(GET _shader 0 _entry)
  list(GET _shader 1 _profile)
  list(GET _shader 2 _name)
  set(_out "${FOC_SHADER_DIR}/nv12_${_entry}.h")
  add_custom_command(
    OUTPUT "${_out}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FOC_SHADER_DIR}"
    COMMAND "${FOC_FXC}" /nologo /T ${_profile} /E ${_entry} /O3 /Qstrip_reflect /Qstrip_debug /Qstrip_priv
            /Vn ${_name} /Fh "${_out}" "${FOC_NV12_HLSL}"
    DEPENDS "${FOC_NV12_HLSL}"
    COMMENT "fxc: NV12 ${_entry} shader"
    VERBATIM)
  list(APPEND FOC_NV12_SHADERS "${_out}")
endforeach()
target_sources(foc_core PRIVATE ${FOC_NV12_SHADERS} "${FOC_NV12_HLSL}")
add_custom_target(foc_core_shaders DEPENDS ${FOC_NV12_SHADERS})
add_dependencies(foc_generated foc_core_shaders)
set_source_files_properties("${FOC_NV12_HLSL}" PROPERTIES HEADER_FILE_ONLY TRUE)
target_include_directories(foc_core PRIVATE "${FOC_SHADER_DIR}")
# mfplat, mfuuid, ole32: Media Foundation, for the video encoders (video/).
target_link_libraries(foc_core PUBLIC ws2_32 iphlpapi dnsapi secur32 bcrypt advapi32 mfplat mfuuid ole32 d3d11 dxgi dxguid)
# Trim <Windows.h>; PRIVATE because the component needs the full header for the SDK.
target_compile_definitions(foc_core PRIVATE WIN32_LEAN_AND_MEAN)
# Not Windows': most files here do without, and its macros (small, near, GetObject) would be in all of them.
foc_precompile(foc_core
  <algorithm> <array> <atomic> <chrono> <cmath> <condition_variable> <cstddef> <cstdint> <format> <functional>
  <iterator> <limits> <memory> <mutex> <optional> <span> <string> <string_view> <utility> <vector>)
# One precompiled header is for one set of flags, and these have their own.
set_source_files_properties(${FOC_SPEED_SOURCES} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
foc_first_party(foc_core)
