cmake_minimum_required(VERSION 3.29)

# Single source of truth for the component version (Semantic Versioning 2.0.0).
project(foo_out_chromecast VERSION 0.0.112 LANGUAGES CXX RC)

# Compilers, by target architecture (always configure through CMakePresets.json;
# cmake/toolchain.cmake explains the choice):
#
#   x86, x64  clang-cl. This is where the strict policy lives: -Weverything,
#             thread-safety and lifetime analysis, clang-tidy, the static analyzer.
#   arm64ec   MSVC cl.exe, because clang cannot compile the foobar2000 SDK for it.
#
# Linking, archiving and resources are LLVM tools for all three.
if(NOT FOC_ARCH)
  message(FATAL_ERROR "FOC_ARCH is not set; configure through CMakePresets.json")
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  set(FOC_COMPILER_IS_CLANG_CL ON)
  # Link-time optimisation for release builds (x64: about 17% smaller). Not for
  # ARM64EC: its objects come from MSVC, which lld-link cannot optimise across.
  # Full rather than thin (which CMake's own IPO switch selects): thin LTO renames
  # promoted symbols with a hash of each source file's absolute path, so the PDB
  # would depend on the build directory.
  add_compile_options("$<$<CONFIG:Release>:-flto=full>")
  if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS 23)
    message(FATAL_ERROR "LLVM 23 or newer is required (found ${CMAKE_CXX_COMPILER_VERSION})")
  endif()
elseif(MSVC AND FOC_ARCH STREQUAL "arm64ec")
  set(FOC_COMPILER_IS_CLANG_CL OFF)
else()
  message(FATAL_ERROR "Unsupported compiler/architecture combination; configure through CMakePresets.json")
endif()

include(CMakeDependentOption)
cmake_dependent_option(FOC_ENABLE_CLANG_TIDY
  "Run clang-tidy (incl. the Clang Static Analyzer) on project sources" ON
  "FOC_COMPILER_IS_CLANG_CL" OFF)
option(FOC_BUILD_TESTS "Build unit tests" ON)
option(FOC_BUILD_TOOLS "Build the cast_probe diagnostic tool" ON)
option(FOC_BUILD_EXPERIMENTS "Build throwaway experiments (never released)" OFF)
# Diagnostics only, never released: every allocation of ours counted by its call stack
# while the picture test runs, written beside its file (core/diagnostics/own_heap.h).
option(FOC_ALLOC_SITES "Count our allocations by call stack in the picture test (never released)" OFF)
if(FOC_ALLOC_SITES)
  add_compile_definitions(FOC_ALLOC_SITES=1)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++20 modules here; skip the per-file dependency scan.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Static CRT: foobar2000 ships its own (older) copy of the VC runtime next to the exe,
# which must not be older than the toolset a component was built with. Linking the
# runtime statically removes that coupling.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# But the C runtime proper comes from Windows (the "hybrid" way): ucrtbase.dll is part of
# Windows 10 and later with a fixed interface, and foobar2000 imports it itself, so it
# is there wherever a component is loaded - unlike the C++ runtime above, it cannot be
# too old for us. The C++ library and the compiler's own support stay linked in.
# Release only: the debug C runtime's DLL is on no user's machine.
option(FOC_UCRT_FROM_WINDOWS "Take the C runtime from Windows' ucrtbase.dll instead of linking it in" ON)
if(FOC_UCRT_FROM_WINDOWS)
  add_link_options("$<$<CONFIG:Release>:/NODEFAULTLIB:libucrt.lib>" "$<$<CONFIG:Release>:/DEFAULTLIB:ucrt.lib>")
endif()

# Release builds favour size: nearly all of this code runs a few times a second and
# gains nothing from being optimised for speed (measured: 20% smaller). The two
# files with per-sample loops opt back in to /O2; see src/core/CMakeLists.txt.
set(CMAKE_CXX_FLAGS_RELEASE "/O1 /Ob2 /DNDEBUG")
# /Z7: CodeView in the objects. Deterministic, no mspdbsrv contention; the linker
# produces the .pdb for every configuration.
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "Embedded")

message(STATUS "foo_out_chromecast ${PROJECT_VERSION} [${FOC_ARCH}]")
if(FOC_COMPILER_IS_CLANG_CL)
  message(STATUS "  clang-cl     ${CMAKE_CXX_COMPILER_VERSION}")
  message(STATUS "  MSVC toolset ${FOC_MSVC_TOOLS_DIR}")
  message(STATUS "  Windows SDK  ${FOC_WINSDK_VERSION}")
else()
  message(STATUS "  MSVC cl      ${CMAKE_CXX_COMPILER_VERSION}")
  message(STATUS "  MSVC toolset ${FOC_MSVC_TOOLS_DIR}")
  message(STATUS "  Windows SDK  ${FOC_WINSDK_VERSION}")
endif()

include(cmake/Reproducible.cmake)
include(cmake/Strict.cmake)
include(cmake/OutsideHeaders.cmake)
include(cmake/Fb2kSdk.cmake)

# The headers made during the build (compiled shaders), without compiling anything else:
# what tools/analyze.py needs before it can analyze the sources.
add_custom_target(foc_generated)

add_subdirectory(src/core)
add_subdirectory(src/component)
if(FOC_BUILD_EXPERIMENTS)
  add_subdirectory(experiments/vis_host)
  add_subdirectory(experiments/encoders)
endif()

if(FOC_BUILD_TOOLS)
  add_subdirectory(tools)
endif()

if(FOC_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# Last: it goes through every target above.
foc_watch_outside_headers("${CMAKE_SOURCE_DIR}")
