# Downloads and unpacks the pinned foobar2000 SDK into third_party/foobar2000-sdk.
# Usage: cmake -P cmake/FetchFb2kSdk.cmake
#
# The archive is verified against a pinned SHA-256, so the inputs of a build are
# fixed even though the SDK is not committed to the repository.
cmake_minimum_required(VERSION 3.29)

set(_version "2026-12-03")
set(_sha256 "76c028ca824ef3ffd8f1339ea98c9cceebfce7f47aa5416ae0cdee7277e26150")
set(_url "https://www.foobar2000.org/downloads/SDK-${_version}.7z")

get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_archive "${_root}/third_party/_dl/SDK-${_version}.7z")
set(_dest "${_root}/third_party/foobar2000-sdk")

if(NOT EXISTS "${_archive}")
  message(STATUS "Downloading ${_url}")
  file(DOWNLOAD "${_url}" "${_archive}" EXPECTED_HASH SHA256=${_sha256} TLS_VERIFY ON STATUS _status)
  list(GET _status 0 _code)
  if(NOT _code EQUAL 0)
    file(REMOVE "${_archive}")
    message(FATAL_ERROR "Download failed: ${_status}")
  endif()
else()
  file(SHA256 "${_archive}" _actual)
  if(NOT _actual STREQUAL _sha256)
    message(FATAL_ERROR "SHA-256 mismatch for ${_archive}\n expected ${_sha256}\n actual   ${_actual}")
  endif()
endif()

file(REMOVE_RECURSE "${_dest}")
file(MAKE_DIRECTORY "${_dest}")
# TOUCH: dated now, not as in the archive. A new SDK's files are often older than what was last compiled
# here, and a build would then keep objects made with the old one's headers.
file(ARCHIVE_EXTRACT INPUT "${_archive}" DESTINATION "${_dest}" TOUCH)
message(STATUS "foobar2000 SDK ${_version} ready in ${_dest}")
