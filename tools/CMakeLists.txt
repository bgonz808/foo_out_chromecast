# cast_probe: command-line diagnostic that exercises the core against real devices
# without foobar2000 (discovery, connect/launch, and an optional test tone).
add_executable(cast_probe cast_probe.cpp av_test.cpp av_test.h test_video.cpp test_video.h)
# Media Foundation: the test clip for the video command is made with Windows' own encoder.
target_link_libraries(cast_probe PRIVATE foc_core iphlpapi mfplat mfreadwrite mfuuid ole32)
target_compile_definitions(cast_probe PRIVATE WIN32_LEAN_AND_MEAN)
foc_first_party(cast_probe)
foc_harden(cast_probe)
foc_reproducible_pdb(cast_probe)

# encoder_probe: which hardware encoders start in this process, built twice - as any
# program is, and marked for the discrete card (the export NVIDIA's and AMD's drivers read).
foreach(probe encoder_probe encoder_probe_discrete)
  add_executable(${probe} encoder_probe.cpp)
  target_link_libraries(${probe} PRIVATE foc_core mfplat mfuuid ole32 winmm)
  target_compile_definitions(${probe} PRIVATE WIN32_LEAN_AND_MEAN)
  foc_first_party(${probe})
  foc_harden(${probe})
  foc_reproducible_pdb(${probe})
endforeach()
target_compile_definitions(encoder_probe_discrete PRIVATE FOC_PREFER_DISCRETE)

# gpu_load: a steady load on one card's shader engine, to measure the picture while the card
# is busy with other work (a measuring tool, not part of a release).
add_executable(gpu_load gpu_load.cpp)
target_link_libraries(gpu_load PRIVATE d3d11 d3dcompiler dxgi dxguid)
target_compile_definitions(gpu_load PRIVATE WIN32_LEAN_AND_MEAN)
foc_first_party(gpu_load)
foc_harden(gpu_load)
foc_reproducible_pdb(gpu_load)

# foc_zip: deterministic zip writer used by cmake/BuildRelease.cmake to assemble the
# release archives (general-purpose archivers embed file-system timestamps).
add_executable(foc_zip foc_zip.cpp)
foc_first_party(foc_zip)
foc_harden(foc_zip)
foc_reproducible_pdb(foc_zip)

# foc_flac: encodes a WAV file with the project's FLAC encoder, so that the result
# can be checked against the reference decoder.
add_executable(foc_flac foc_flac.cpp)
target_link_libraries(foc_flac PRIVATE foc_core)
target_compile_definitions(foc_flac PRIVATE WIN32_LEAN_AND_MEAN)
foc_first_party(foc_flac)
foc_harden(foc_flac)
foc_reproducible_pdb(foc_flac)

# A measuring tool, not part of a release: built only with the experiments. (Its
# C++/WinRT headers do not compile in every configuration.)
if(FOC_BUILD_EXPERIMENTS)
  # foc_capture: captures a window (Windows.Graphics.Capture) and encodes it to H.264
  # (Media Foundation), to measure what casting a visualisation would cost.
  add_executable(foc_capture foc_capture.cpp)
  target_include_directories(foc_capture SYSTEM PRIVATE "${FOC_WINSDK_DIR}/Include/${FOC_WINSDK_VERSION}/cppwinrt")
  target_link_libraries(foc_capture PRIVATE d3d11 dxgi mfplat mfreadwrite mfuuid ole32 windowsapp)
  target_compile_definitions(foc_capture PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  foc_first_party(foc_capture)
  foc_harden(foc_capture)
  foc_reproducible_pdb(foc_capture)
endif()
