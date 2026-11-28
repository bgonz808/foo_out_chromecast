# EXPERIMENT (FOC_BUILD_EXPERIMENTS): lists Windows' H.264/HEVC encoders and what each supports.
add_executable(foc_list_encoders list.cpp)
target_link_libraries(foc_list_encoders PRIVATE mfplat mfuuid ole32)
target_compile_definitions(foc_list_encoders PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
