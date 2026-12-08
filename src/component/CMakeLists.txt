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
  video/host/stand_in_playlists.h
  video/layout/band_worker.cpp
  video/layout/band_worker.h
  video/layout/cover_style.h
  video/layout/flat_style.cpp
  video/layout/flat_style.h
  video/layout/layout_c.cpp
  video/layout/layout_c.h
  video/layout/layout_choice.cpp
  video/layout/layout_choice.h
  video/layout/layout_feed.cpp
  video/layout/layout_feed.h
  video/layout/release_watch.cpp
  video/layout/release_watch.h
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
  pages/video_page.cpp
  resume.cpp
  session/session_keeper.cpp
  session/session_keeper.h
  settings.cpp
  settings.h
  status.cpp
  status.h
  video/video_board.cpp
  video/video_board.h
  video/picture_keeper.cpp
  video/picture_keeper.h
  video/video_pipeline.cpp
  video/video_pipeline.h
  video/preview_presenter.cpp
  video/preview_presenter.h
  video/video_preview.cpp
  video/video_settings.h
  video/start_report.cpp
  video/vis_host.cpp
  video/vis_host.h
  "${FOC_GENERATED_DIR}/version.rc")

target_include_directories(foo_out_chromecast PRIVATE "${FOC_GENERATED_DIR}")
# d2d1, dwrite, windowscodecs: the preview is drawn with Direct2D, as the cast picture will be.
target_link_libraries(foo_out_chromecast PRIVATE foc_core fb2k::client fb2k::sdk fb2k::pfc d2d1 dwrite windowscodecs dwmapi uxtheme d3d11 dxgi dxguid dcomp winmm)
if(FOC_COMPILER_IS_CLANG_CL)
  # foobar2000 services are reference-counted and destroyed through the SDK's own
  # most-derived wrapper (service_impl_t), never through a base pointer, so their
  # destructors are non-virtual by design.
  target_compile_options(foo_out_chromecast PRIVATE -Wno-non-virtual-dtor)
endif()

foc_first_party(foo_out_chromecast)
foc_harden(foo_out_chromecast)
foc_reproducible_pdb(foo_out_chromecast)
