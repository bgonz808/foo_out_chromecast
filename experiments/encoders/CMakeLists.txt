# EXPERIMENT (FOC_BUILD_EXPERIMENTS): lists Windows' H.264/HEVC encoders and what each supports.
add_executable(foc_list_encoders list.cpp)
target_link_libraries(foc_list_encoders PRIVATE mfplat mfuuid ole32)
target_compile_definitions(foc_list_encoders PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)

# Encodes a file of raw NV12 frames with a hardware encoder driven directly.
add_executable(foc_encode encode.cpp)
target_link_libraries(foc_encode PRIVATE foc_core mfplat mfuuid ole32 d3d11 dxgi)
target_compile_definitions(foc_encode PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
