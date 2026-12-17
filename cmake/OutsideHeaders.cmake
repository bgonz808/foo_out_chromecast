# The headers that are not ours - Windows', the C++ library's, the foobar2000 SDK's - are most of what
# compiling one of our files reads. Two things here are about them.
#
#  * foc_precompile(): a target reads them once, not once a file (a precompiled header). Only theirs:
#    editing a header of ours must not read the rest again. What is in it is included in every file of
#    the target, so it would hide a missing #include: the `check` preset does without, and shows it.
#
#  * foc_watch_outside_headers(): when one of them, the compiler or the linker is another one, everything
#    is built again. Ninja alone misses some: it looks for a newer date, while an updated SDK's files are
#    often older than what was last built here; for MSVC it watches no header of Windows or the C++ library;
#    and a compiler or linker replaced in place it does not watch at all. The compilers do not notice either:
#    with an outdated precompiled header they mix old and new, or keep the old, and say nothing.
#    So before anything is compiled their contents are compared (cmake/WatchOutside.cmake).
option(FOC_PRECOMPILED_HEADERS "Read the headers of Windows, the C++ library and the foobar2000 SDK once a target" ON)

set(FOC_OUTSIDE_DIR "${CMAKE_BINARY_DIR}/outside")
set(FOC_OUTSIDE_STAMP "${FOC_OUTSIDE_DIR}/stamp/foc_outside.h")

# How the compiler is asked what it reads: as our files are compiled.
separate_arguments(_foc_outside_flags WINDOWS_COMMAND "${CMAKE_CXX_FLAGS}")
if(FOC_COMPILER_IS_CLANG_CL)
  list(PREPEND _foc_outside_flags "--target=${CMAKE_CXX_COMPILER_TARGET}")
  set(_foc_outside_std "-std:c++20")
else()
  set(_foc_outside_std "/std:c++20")
endif()
file(CONFIGURE OUTPUT "${FOC_OUTSIDE_DIR}/settings.cmake" @ONLY CONTENT [[
set(ROOT [==[@CMAKE_SOURCE_DIR@]==])
set(COMPILER [==[@CMAKE_CXX_COMPILER@]==])
set(OTHER_TOOLS [==[@CMAKE_LINKER@;@CMAKE_AR@;@CMAKE_RC_COMPILER@;@CMAKE_MT@]==])
set(CLANG_CL @FOC_COMPILER_IS_CLANG_CL@)
set(FLAGS [==[@_foc_outside_flags@;@_foc_outside_std@;/nologo;/EHsc;/DUNICODE;/D_UNICODE;/DNOMINMAX;/D_WIN32_WINNT=0x0A00;/DSECURITY_WIN32]==])
]])
add_custom_target(foc_outside
  COMMAND "${CMAKE_COMMAND}" "-DDIR=${FOC_OUTSIDE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/WatchOutside.cmake"
  BYPRODUCTS "${FOC_OUTSIDE_STAMP}"
  COMMENT "Headers of Windows, the C++ library and the foobar2000 SDK: any changes?"
  VERBATIM)

# foc_precompile(<target> <header>...): outside headers only, as <name>: with a full path in it the file
# CMake makes of them, whose digest MSVC puts in the debug information, would differ with the folder.
function(foc_precompile target)
  if(FOC_PRECOMPILED_HEADERS)
    target_include_directories(${target} SYSTEM PRIVATE "${FOC_OUTSIDE_DIR}/stamp")
    target_precompile_headers(${target} PRIVATE <foc_outside.h> ${ARGN})
    if(FOC_COMPILER_IS_CLANG_CL)
      # It keeps the spelling a file was first asked for by, <windows.h> in Windows' own headers, and
      # takes that for the file's name: our <Windows.h> is then "wrong". The `check` preset has this on.
      target_compile_options(${target} PRIVATE -Wno-nonportable-system-include-path)
    endif()
  endif()
endfunction()

# Every C++ file and resource of every target made so far, below `directory`, is compiled again when the
# stamp is newer, and so linked again.
# And a target of many files has to have them precompiled, or to say FOC_WITHOUT_PRECOMPILED_HEADERS (a
# property): without, it would be built just as well, only slowly, and nothing else would tell.
function(foc_watch_outside_headers directory)
  get_property(_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
  foreach(_target IN LISTS _targets)
    get_target_property(_type ${_target} TYPE)
    if(_type MATCHES "^(STATIC_LIBRARY|SHARED_LIBRARY|OBJECT_LIBRARY|EXECUTABLE)$")
      add_dependencies(${_target} foc_outside)
      get_target_property(_sources ${_target} SOURCES)
      list(FILTER _sources INCLUDE REGEX "\\.cpp$")
      list(LENGTH _sources _count)
      get_target_property(_precompiled ${_target} PRECOMPILE_HEADERS)
      get_target_property(_without ${_target} FOC_WITHOUT_PRECOMPILED_HEADERS)
      if(FOC_PRECOMPILED_HEADERS AND _count GREATER 10 AND NOT _precompiled AND NOT _without)
        message(FATAL_ERROR "${_target} has ${_count} files and reads the outside headers once for each: "
          "give it foc_precompile(), or set its property FOC_WITHOUT_PRECOMPILED_HEADERS")
      endif()
      # With their full paths: a relative one would be taken from here, not from the target's folder, and
      # name no file, without a word.
      get_target_property(_compiled ${_target} SOURCES)
      get_target_property(_folder ${_target} SOURCE_DIR)
      list(FILTER _compiled INCLUDE REGEX "\\.(cpp|rc)$")
      foreach(_file IN LISTS _compiled)
        cmake_path(ABSOLUTE_PATH _file BASE_DIRECTORY "${_folder}")
        if(NOT EXISTS "${_file}")
          message(FATAL_ERROR "${_target}: there is no ${_file} to compile again when the outside headers change")
        endif()
        set_property(SOURCE "${_file}" TARGET_DIRECTORY ${_target} APPEND PROPERTY OBJECT_DEPENDS "${FOC_OUTSIDE_STAMP}")
      endforeach()
    endif()
  endforeach()
  get_property(_directories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
  foreach(_directory IN LISTS _directories)
    foc_watch_outside_headers("${_directory}")
  endforeach()
endfunction()
