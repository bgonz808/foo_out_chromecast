# Proves the release is reproducible.
#
#   cmake -P cmake/BuildRelease.cmake        (first, to produce dist/)
#   cmake -P cmake/CheckReproducible.cmake
#
# Copies the sources to a *different* directory, builds the release there from
# scratch, and compares every digest with the ones in dist/SHA256SUMS.txt. A
# different path is the interesting case: it catches absolute paths leaking into
# binaries or debug information, on top of timestamps and ordering effects.
cmake_minimum_required(VERSION 3.29)

get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT EXISTS "${ROOT}/dist/SHA256SUMS.txt")
  message(FATAL_ERROR "dist/SHA256SUMS.txt not found; run cmake -P cmake/BuildRelease.cmake first")
endif()

if(NOT DEFINED REPRO_DIR)
  # Deliberately a different depth and name than the original checkout.
  set(REPRO_DIR "$ENV{TEMP}/foc-repro/second/copy")
endif()
file(TO_CMAKE_PATH "${REPRO_DIR}" REPRO_DIR)
message(STATUS "Rebuilding in ${REPRO_DIR}")

file(REMOVE_RECURSE "${REPRO_DIR}")
file(MAKE_DIRECTORY "${REPRO_DIR}")
foreach(_item IN ITEMS CMakeLists.txt CMakePresets.json CHANGELOG.md .clang-tidy .clang-format cmake src tests tools)
  file(COPY "${ROOT}/${_item}" DESTINATION "${REPRO_DIR}")
endforeach()
# The SDK is an input like any other source; copy it rather than download it again.
file(COPY "${ROOT}/third_party/foobar2000-sdk" DESTINATION "${REPRO_DIR}/third_party")

execute_process(
  COMMAND "${CMAKE_COMMAND}" -P "${REPRO_DIR}/cmake/BuildRelease.cmake"
  OUTPUT_QUIET
  COMMAND_ERROR_IS_FATAL ANY)

file(READ "${ROOT}/dist/SHA256SUMS.txt" _first)
file(READ "${REPRO_DIR}/dist/SHA256SUMS.txt" _second)
if(_first STREQUAL _second)
  message(STATUS "REPRODUCIBLE: both builds produced identical files")
  message("${_first}")
  file(REMOVE_RECURSE "${REPRO_DIR}")
else()
  message("--- ${ROOT}/dist/SHA256SUMS.txt\n${_first}")
  message("--- ${REPRO_DIR}/dist/SHA256SUMS.txt\n${_second}")
  message(FATAL_ERROR "NOT REPRODUCIBLE: digests differ (second build kept in ${REPRO_DIR})")
endif()
