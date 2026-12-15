# Builds the release: all three architectures, tests, and the installable package.
#
#   cmake -P cmake/BuildRelease.cmake
#
# Or in steps, so that several machines can share it (.github/workflows/build.yml):
#   cmake -DSTEP=build -DARCH=<x86|x64|arm64ec> -P cmake/BuildRelease.cmake   one architecture, tested
#   cmake -DSTEP=package -P cmake/BuildRelease.cmake                          the package, from all three
#
# Output (in dist/):
#   foo_out_chromecast-<version>.fb2k-component   install by opening it with foobar2000
#   foo_out_chromecast-<version>-symbols.zip      matching PDBs, per architecture
#   SHA256SUMS.txt                                digests of every binary and archive
# And build/release-notes.md, the release page's text: ReleaseNotes.md.in with this version's
# section of CHANGELOG.md.
#
# A .fb2k-component is a zip whose root holds the x86 build and whose x64/ and
# arm64ec/ folders hold the other architectures; foobar2000 picks the right one.
#
# Everything here is deterministic: the same sources and toolchain produce
# byte-identical files (see cmake/CheckReproducible.cmake, which proves it).
cmake_minimum_required(VERSION 3.29)

get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

file(READ "${ROOT}/CMakeLists.txt" _lists)
if(NOT _lists MATCHES "project\\(foo_out_chromecast VERSION ([0-9]+\\.[0-9]+\\.[0-9]+)")
  message(FATAL_ERROR "Cannot find the project version in CMakeLists.txt")
endif()
set(VERSION "${CMAKE_MATCH_1}")

# What would make a wrong release is said before anything is built: a tag that names another
# version than the sources do (v<version>, or v<version>-rc1 for a pre-release)...
if("$ENV{GITHUB_REF_TYPE}" STREQUAL "tag")
  string(REPLACE "." "\\." _version_pattern "${VERSION}")
  if(NOT "$ENV{GITHUB_REF_NAME}" MATCHES "^v${_version_pattern}(-.+)?$")
    message(FATAL_ERROR "The tag is $ENV{GITHUB_REF_NAME}, but CMakeLists.txt says ${VERSION}")
  endif()
endif()
# ...and a version CHANGELOG.md has nothing about.
file(READ "${ROOT}/CHANGELOG.md" _changelog)
set(_heading "\n## ${VERSION}\n")
string(FIND "${_changelog}" "${_heading}" _at)
if(_at EQUAL -1)
  message(FATAL_ERROR "CHANGELOG.md has no section \"## ${VERSION}\"")
endif()
string(LENGTH "${_heading}" _length)
math(EXPR _at "${_at} + ${_length}")
string(SUBSTRING "${_changelog}" ${_at} -1 CHANGES)
string(FIND "${CHANGES}" "\n## " _end)
string(SUBSTRING "${CHANGES}" 0 ${_end} CHANGES)
string(STRIP "${CHANGES}" CHANGES)
# A release page shows every line break, so wrapped lines are joined.
string(REGEX REPLACE "\n +([^ -])" " \\1" CHANGES "${CHANGES}")

# The archives are written by the project's own foc_zip (built as part of the x64
# build): it records only member names and bytes, in the order given, so the same
# inputs always yield the same archive. General-purpose archivers embed file-system
# timestamps and are not reproducible.
set(FOC_ZIP "${ROOT}/build/x64/tools/Release/foc_zip.exe")

function(run)
  execute_process(COMMAND ${ARGN} WORKING_DIRECTORY "${ROOT}" COMMAND_ERROR_IS_FATAL ANY)
endfunction()

set(ARCHES x86 x64 arm64ec)
# What each has to build; the other tools are not part of a release (the Debug build has them all).
set(TARGETS_x86 foo_out_chromecast foc_tests)
set(TARGETS_x64 foo_out_chromecast foc_tests foc_zip)
set(TARGETS_arm64ec foo_out_chromecast foc_tests)
# ARM64EC binaries cannot run on an x64 machine: its tests are run on an ARM one, where there is one
# (build/arm64ec/tests/Release/foc_tests.exe needs nothing but Windows).
set(TESTED_HERE x86 x64)
if(NOT DEFINED STEP)
  set(STEP "all")
endif()
if(NOT STEP MATCHES "^(all|build|package)$")
  message(FATAL_ERROR "STEP is build or package, not ${STEP}")
endif()
if(STEP STREQUAL "build")
  if(NOT ARCH IN_LIST ARCHES)
    message(FATAL_ERROR "ARCH is one of ${ARCHES}, not ${ARCH}")
  endif()
  set(ARCHES "${ARCH}")
endif()

# ---------------------------------------------------------------- build + test
if(NOT STEP STREQUAL "package")
  foreach(arch IN LISTS ARCHES)
    message(STATUS "==== ${arch}: configure")
    run("${CMAKE_COMMAND}" --preset ${arch})
    message(STATUS "==== ${arch}: build (Release)")
    run("${CMAKE_COMMAND}" --build --preset ${arch}-release --target ${TARGETS_${arch}})
  endforeach()

  foreach(arch IN LISTS ARCHES)
    if(arch IN_LIST TESTED_HERE)
      message(STATUS "==== ${arch}: test")
      run("${CMAKE_CTEST_COMMAND}" --preset ${arch}-release)
    endif()
  endforeach()
endif()
if(STEP STREQUAL "build")
  return()
endif()

# ---------------------------------------------------------------- stage
set(DIST "${ROOT}/dist")
set(STAGE "${ROOT}/build/package")
# Remove only what this script produces: dist/ may hold other files of the user's.
file(GLOB _foc_old_outputs "${DIST}/foo_out_chromecast-*.fb2k-component" "${DIST}/foo_out_chromecast-*-symbols.zip"
     "${DIST}/SHA256SUMS.txt")
file(REMOVE_RECURSE "${STAGE}" ${_foc_old_outputs})
file(MAKE_DIRECTORY "${STAGE}/component/x64" "${STAGE}/component/arm64ec" "${DIST}")
file(MAKE_DIRECTORY "${STAGE}/symbols/x86" "${STAGE}/symbols/x64" "${STAGE}/symbols/arm64ec")

set(NAME "foo_out_chromecast")
foreach(arch IN ITEMS x86 x64 arm64ec)
  set(_out "${ROOT}/build/${arch}/src/component/Release")
  if(arch STREQUAL "x86")
    set(_component_dir "${STAGE}/component")
  else()
    set(_component_dir "${STAGE}/component/${arch}")
  endif()
  file(COPY "${_out}/${NAME}.dll" DESTINATION "${_component_dir}")
  file(COPY "${_out}/${NAME}.pdb" DESTINATION "${STAGE}/symbols/${arch}")
endforeach()

# ---------------------------------------------------------------- archive
set(COMPONENT "${DIST}/${NAME}-${VERSION}.fb2k-component")
run("${FOC_ZIP}" "${COMPONENT}" "${STAGE}/component"
    "${NAME}.dll" "x64/${NAME}.dll" "arm64ec/${NAME}.dll")

set(SYMBOLS "${DIST}/${NAME}-${VERSION}-symbols.zip")
run("${FOC_ZIP}" "${SYMBOLS}" "${STAGE}/symbols"
    "x86/${NAME}.pdb" "x64/${NAME}.pdb" "arm64ec/${NAME}.pdb")

# ---------------------------------------------------------------- digests
set(_sums "")
foreach(_entry IN ITEMS
    "component/${NAME}.dll|x86/${NAME}.dll"
    "component/x64/${NAME}.dll|x64/${NAME}.dll"
    "component/arm64ec/${NAME}.dll|arm64ec/${NAME}.dll"
    "symbols/x86/${NAME}.pdb|x86/${NAME}.pdb"
    "symbols/x64/${NAME}.pdb|x64/${NAME}.pdb"
    "symbols/arm64ec/${NAME}.pdb|arm64ec/${NAME}.pdb")
  string(REPLACE "|" ";" _pair "${_entry}")
  list(GET _pair 0 _file)
  list(GET _pair 1 _label)
  file(SHA256 "${STAGE}/${_file}" _hash)
  string(APPEND _sums "${_hash}  ${_label}\n")
endforeach()
foreach(_archive IN ITEMS "${COMPONENT}" "${SYMBOLS}")
  file(SHA256 "${_archive}" _hash)
  get_filename_component(_label "${_archive}" NAME)
  string(APPEND _sums "${_hash}  ${_label}\n")
endforeach()
file(WRITE "${DIST}/SHA256SUMS.txt" "${_sums}")

# ---------------------------------------------------------------- release page
configure_file("${CMAKE_CURRENT_LIST_DIR}/ReleaseNotes.md.in" "${ROOT}/build/release-notes.md" @ONLY)

message(STATUS "==== done: ${COMPONENT}")
message("${_sums}")
