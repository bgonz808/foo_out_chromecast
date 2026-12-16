# foobar2000 SDK (third_party/foobar2000-sdk), built from source with the same
# compiler as the component. The SDK ships only .vcxproj files, so the three libraries
# a component needs are described here.
#
#   fb2k::pfc     - Peter's foundation classes
#   fb2k::sdk     - service declarations + helpers (links shared.dll's import lib)
#   fb2k::client  - component entry point; an OBJECT library because it carries the
#                   exported foobar2000_get_interface symbol, which a linker would
#                   drop from a static archive.
#
# All of it is treated as third-party: warnings off, no clang-tidy, SYSTEM includes.

set(FB2K_SDK_VERSION "2026-12-03")
set(FB2K_SDK_SHA256 "76c028ca824ef3ffd8f1339ea98c9cceebfce7f47aa5416ae0cdee7277e26150")
set(FB2K_SDK_ROOT "${CMAKE_SOURCE_DIR}/third_party/foobar2000-sdk")

if(NOT EXISTS "${FB2K_SDK_ROOT}/foobar2000/SDK/foobar2000.h")
  message(FATAL_ERROR
    "foobar2000 SDK ${FB2K_SDK_VERSION} not found in ${FB2K_SDK_ROOT}.\n"
    "Run: cmake -P cmake/FetchFb2kSdk.cmake")
endif()

# Import library for foobar2000's shared.dll, one per architecture.
if(FOC_ARCH STREQUAL "x64")
  set(_fb2k_shared_lib "${FB2K_SDK_ROOT}/foobar2000/shared/shared-x64.lib")
elseif(FOC_ARCH STREQUAL "arm64ec")
  set(_fb2k_shared_lib "${FB2K_SDK_ROOT}/foobar2000/shared/shared-ARM64EC.lib")
else()
  set(_fb2k_shared_lib "${FB2K_SDK_ROOT}/foobar2000/shared/shared-Win32.lib")
endif()

function(_fb2k_third_party target)
  target_compile_definitions(${target} PUBLIC UNICODE _UNICODE)
  target_compile_options(${target} PRIVATE /w /utf-8)
  target_include_directories(${target} SYSTEM PUBLIC
    "${FB2K_SDK_ROOT}"
    "${FB2K_SDK_ROOT}/foobar2000")
  set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "" FOLDER "third_party")
endfunction()

# ---- pfc
file(GLOB _pfc_sources CONFIGURE_DEPENDS "${FB2K_SDK_ROOT}/pfc/*.cpp")
# Non-Windows implementations.
list(FILTER _pfc_sources EXCLUDE REGEX "/(nix-objects|synchro_nix)\\.cpp$")
add_library(fb2k_pfc STATIC ${_pfc_sources})
_fb2k_third_party(fb2k_pfc)
foc_precompile(fb2k_pfc <pfc/pfc-lite.h>)
add_library(fb2k::pfc ALIAS fb2k_pfc)

# ---- SDK
file(GLOB _sdk_sources CONFIGURE_DEPENDS "${FB2K_SDK_ROOT}/foobar2000/SDK/*.cpp")
add_library(fb2k_sdk STATIC ${_sdk_sources})
_fb2k_third_party(fb2k_sdk)
target_link_libraries(fb2k_sdk PUBLIC fb2k_pfc "${_fb2k_shared_lib}")
# What its files include first.
foc_precompile(fb2k_sdk <SDK/foobar2000-sdk-pch.h>)
add_library(fb2k::sdk ALIAS fb2k_sdk)

# ---- component client
add_library(fb2k_client OBJECT
  "${FB2K_SDK_ROOT}/foobar2000/foobar2000_component_client/component_client.cpp")
_fb2k_third_party(fb2k_client)
target_link_libraries(fb2k_client PUBLIC fb2k_sdk)
add_library(fb2k::client ALIAS fb2k_client)
