# EXPERIMENT (FOC_BUILD_EXPERIMENTS, off by default): see probe.cpp. Not linted, not
# released; it is only ever installed into a throwaway portable foobar2000.
add_library(foo_vis_host_probe SHARED probe.cpp)
target_link_libraries(foo_vis_host_probe PRIVATE fb2k::client fb2k::sdk fb2k::pfc d3d11 dxgi opengl32 mfplat mfreadwrite mfuuid dwmapi d2d1)
if(FOC_COMPILER_IS_CLANG_CL)
  target_compile_options(foo_vis_host_probe PRIVATE -Wno-non-virtual-dtor -Wno-string-conversion)
endif()
# Media Foundation's Direct3D 11 pieces are only declared for Windows 8 and later.
target_compile_definitions(foo_vis_host_probe PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
