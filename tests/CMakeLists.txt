add_executable(foc_tests
  test_cast_message.cpp
  test_delay_histogram.cpp
  test_discovery.cpp
  test_encoder_catalog.cpp
  test_fmp4.cpp
  test_media_messages.cpp
  test_start_timeline.cpp
  test_start_rules.cpp
  test_fixed_text.cpp
  test_flac_wasted_bits.cpp
  test_flac_steady.cpp
  test_let_go_timer.cpp
  test_life_stages.cpp
  test_chart_geometry.cpp
  test_copy_names.cpp
  test_zip_names.cpp
  test_band_grid.cpp
  test_settings_scope.cpp
  test_case_thickness.cpp
  test_case_view.cpp
  test_contrast.cpp
  test_jewel_case.cpp
  test_litany.cpp
  test_release_runs.cpp
  test_remembered.cpp
  test_draw_rate.cpp
  test_draw_scale.cpp
  test_visualizer_defaults.cpp
  test_visualizer_summary.cpp
  test_upscale_cost.cpp
  test_level_limits.cpp
  test_rate_guard.cpp
  test_recent_peak.cpp
  test_holdings.cpp
  test_frames_in_flight.cpp
  test_picture_clock.cpp
  test_picture_pace.cpp
  test_stride_steps.cpp
  test_track_starts.cpp
  test_frame_timing.cpp
  test_waste.cpp
  test_frame_kind.cpp
  test_image_type.cpp
  test_json.cpp
  test_json_view.cpp
  test_keyframe_policy.cpp
  test_main.cpp
  test_pcm_stream.cpp
  test_stream_server.cpp
  test_audio_window.cpp
  test_buffer_pool.cpp
  test_byte_ring.cpp
  test_canvas_card.cpp
  test_card_memory.cpp
  test_av_muxer.cpp
  test_gpu_pictures.cpp
  test_hevc.cpp
  test_codec_ab.cpp
  test_convert_regions.cpp
  test_convert_shader.cpp
  test_encoder_feed.cpp
  test_encoder_hand_over.cpp
  test_opengl_probe.cpp
  test_encoder_qp.cpp
  test_encoder_retune.cpp
  test_stage_timing.cpp
  test_step_rules.cpp
  test_stepped_counter.cpp
  test_video_encoder.cpp
  test_import_redirect.cpp
  test_rolling_series.cpp
  test_route_plan.cpp
  test_scroll_area.cpp
  test_video_stats.cpp
  testing.h
  # Our operator new, counting: tests can say a path allocates nothing once warm.
  ${PROJECT_SOURCE_DIR}/src/core/diagnostics/own_heap.cpp)
target_link_libraries(foc_tests PRIVATE foc_core winmm d3dcompiler opengl32 pdh)
target_compile_definitions(foc_tests PRIVATE WIN32_LEAN_AND_MEAN)
foc_precompile(foc_tests  # (not Windows', as in src/core)
  <algorithm> <array> <atomic> <chrono> <cmath> <condition_variable> <cstddef> <cstdint> <format> <iostream> <limits>
  <memory> <mutex> <optional> <source_location> <span> <string> <string_view> <thread> <utility> <vector>)
foc_first_party(foc_tests)
foc_reproducible_pdb(foc_tests)

add_test(NAME foc_tests COMMAND foc_tests)
