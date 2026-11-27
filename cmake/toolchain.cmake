# Toolchain for all three foobar2000 architectures, targeting the MSVC ABI.
#
#   FOC_ARCH   compiler            linker / archiver / resources
#   x86        clang-cl (LLVM)     lld-link / llvm-lib / llvm-rc
#   x64        clang-cl (LLVM)     lld-link / llvm-lib / llvm-rc
#   arm64ec    cl.exe   (MSVC)     lld-link / llvm-lib / llvm-rc
#
# ARM64EC is foobar2000's ARM architecture ("emulation compatible": ARM64 code using
# the x64 ABI). It is compiled with MSVC because the foobar2000 SDK uses x86 SIMD
# intrinsics on every target that defines _M_X64, which ARM64EC does; MSVC emulates
# those intrinsics there, while clang (as of LLVM 23) deliberately omits them.
# Everything after the compiler is the same LLVM tooling for all three, which is
# what keeps the outputs reproducible (the Microsoft linker records absolute paths
# and randomly named temporary files in its PDBs).
#
# The compiler, the MSVC toolset (headers + CRT/STL libraries) and the Windows SDK
# are resolved here and passed explicitly, so a build needs no "Developer Command
# Prompt" and always uses the newest installed versions unless pinned with
# -DFOC_LLVM_ROOT / -DFOC_MSVC_TOOLS_DIR / -DFOC_WINSDK_VERSION.
include_guard(GLOBAL)

set(CMAKE_SYSTEM_NAME Windows)

if(NOT DEFINED FOC_ARCH)
  set(FOC_ARCH "x64")
endif()

#   _foc_msvc_lib_arch  - subdirectory of the MSVC toolset's lib/
#   _foc_sdk_lib_arch   - subdirectory of the Windows SDK's Lib/<version>/um/
if(FOC_ARCH STREQUAL "x64")
  set(CMAKE_SYSTEM_PROCESSOR AMD64)
  set(_foc_triple "x86_64-pc-windows-msvc")
  set(_foc_msvc_lib_arch "x64")
  set(_foc_sdk_lib_arch "x64")
elseif(FOC_ARCH STREQUAL "x86")
  set(CMAKE_SYSTEM_PROCESSOR X86)
  set(_foc_triple "i686-pc-windows-msvc")
  set(_foc_msvc_lib_arch "x86")
  set(_foc_sdk_lib_arch "x86")
elseif(FOC_ARCH STREQUAL "arm64ec")
  set(CMAKE_SYSTEM_PROCESSOR ARM64)
  # ARM64EC has no library set of its own: the arm64 archives are hybrids holding
  # both ARM64 and ARM64EC objects.
  set(_foc_msvc_lib_arch "arm64")
  set(_foc_sdk_lib_arch "arm64")
else()
  message(FATAL_ERROR "Unsupported FOC_ARCH '${FOC_ARCH}' (expected x86, x64 or arm64ec)")
endif()

# ---------------------------------------------------------------- LLVM
if(NOT FOC_LLVM_ROOT)
  if(DEFINED ENV{LLVM_ROOT})
    file(TO_CMAKE_PATH "$ENV{LLVM_ROOT}" FOC_LLVM_ROOT)
  else()
    file(TO_CMAKE_PATH "$ENV{ProgramFiles}/LLVM" FOC_LLVM_ROOT)
  endif()
endif()
set(FOC_LLVM_ROOT "${FOC_LLVM_ROOT}" CACHE PATH "LLVM installation root")

foreach(_tool clang-cl lld-link llvm-lib llvm-rc llvm-mt)
  if(NOT EXISTS "${FOC_LLVM_ROOT}/bin/${_tool}.exe")
    message(FATAL_ERROR "${_tool}.exe not found under ${FOC_LLVM_ROOT}/bin; set LLVM_ROOT or -DFOC_LLVM_ROOT")
  endif()
endforeach()

# ---------------------------------------------------------------- MSVC toolset (newest)
if(NOT FOC_MSVC_TOOLS_DIR)
  set(_foc_pf86_name "ProgramFiles(x86)")
  file(TO_CMAKE_PATH "$ENV{${_foc_pf86_name}}" _foc_pf86)
  set(_foc_vswhere "${_foc_pf86}/Microsoft Visual Studio/Installer/vswhere.exe")
  if(NOT EXISTS "${_foc_vswhere}")
    message(FATAL_ERROR "vswhere.exe not found; install Visual Studio Build Tools or set -DFOC_MSVC_TOOLS_DIR")
  endif()
  execute_process(
    COMMAND "${_foc_vswhere}" -products * -prerelease -property installationPath
    OUTPUT_VARIABLE _foc_vs_paths
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
  string(REPLACE "\r" "" _foc_vs_paths "${_foc_vs_paths}")
  string(REPLACE "\n" ";" _foc_vs_paths "${_foc_vs_paths}")

  set(_foc_best_version "0")
  foreach(_vs IN LISTS _foc_vs_paths)
    file(TO_CMAKE_PATH "${_vs}" _vs)
    file(GLOB _foc_candidates LIST_DIRECTORIES true "${_vs}/VC/Tools/MSVC/*")
    foreach(_dir IN LISTS _foc_candidates)
      get_filename_component(_ver "${_dir}" NAME)
      if(EXISTS "${_dir}/lib/${_foc_msvc_lib_arch}/libcmt.lib" AND _ver VERSION_GREATER _foc_best_version)
        set(_foc_best_version "${_ver}")
        set(FOC_MSVC_TOOLS_DIR "${_dir}")
      endif()
    endforeach()
  endforeach()
  if(NOT FOC_MSVC_TOOLS_DIR)
    message(FATAL_ERROR "No MSVC toolset with ${_foc_msvc_lib_arch} libraries found")
  endif()
endif()
set(FOC_MSVC_TOOLS_DIR "${FOC_MSVC_TOOLS_DIR}" CACHE PATH "MSVC toolset directory (VC/Tools/MSVC/<version>)")

# ---------------------------------------------------------------- Windows SDK (newest)
if(NOT FOC_WINSDK_DIR)
  cmake_host_system_information(
    RESULT _foc_kits_root
    QUERY WINDOWS_REGISTRY "HKLM/SOFTWARE/Microsoft/Windows Kits/Installed Roots"
    VALUE "KitsRoot10"
    VIEW 32)
  if(NOT _foc_kits_root)
    message(FATAL_ERROR "Windows 10/11 SDK not found in the registry; set -DFOC_WINSDK_DIR")
  endif()
  file(TO_CMAKE_PATH "${_foc_kits_root}" FOC_WINSDK_DIR)
  string(REGEX REPLACE "/+$" "" FOC_WINSDK_DIR "${FOC_WINSDK_DIR}")
endif()
set(FOC_WINSDK_DIR "${FOC_WINSDK_DIR}" CACHE PATH "Windows SDK root (Windows Kits/10)")

if(NOT FOC_WINSDK_VERSION)
  file(GLOB _foc_sdk_candidates LIST_DIRECTORIES true "${FOC_WINSDK_DIR}/Include/*")
  set(FOC_WINSDK_VERSION "0")
  foreach(_dir IN LISTS _foc_sdk_candidates)
    get_filename_component(_ver "${_dir}" NAME)
    if(EXISTS "${_dir}/um/Windows.h"
       AND EXISTS "${FOC_WINSDK_DIR}/Lib/${_ver}/um/${_foc_sdk_lib_arch}/kernel32.Lib"
       AND _ver VERSION_GREATER FOC_WINSDK_VERSION)
      set(FOC_WINSDK_VERSION "${_ver}")
    endif()
  endforeach()
  if(FOC_WINSDK_VERSION STREQUAL "0")
    message(FATAL_ERROR "No usable Windows SDK version under ${FOC_WINSDK_DIR}")
  endif()
endif()
set(FOC_WINSDK_VERSION "${FOC_WINSDK_VERSION}" CACHE STRING "Windows SDK version")
set(CMAKE_SYSTEM_VERSION "${FOC_WINSDK_VERSION}")

# try_compile() re-reads this file in a scratch project; hand it the resolved values.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES
  FOC_ARCH FOC_LLVM_ROOT FOC_MSVC_TOOLS_DIR FOC_WINSDK_DIR FOC_WINSDK_VERSION)

# ---------------------------------------------------------------- tools
set(CMAKE_LINKER "${FOC_LLVM_ROOT}/bin/lld-link.exe")
set(CMAKE_AR "${FOC_LLVM_ROOT}/bin/llvm-lib.exe")
set(CMAKE_RC_COMPILER "${FOC_LLVM_ROOT}/bin/llvm-rc.exe")
set(CMAKE_MT "${FOC_LLVM_ROOT}/bin/llvm-mt.exe")

# lld-link locates the CRT/STL and SDK import libraries from these.
set(_foc_ld_sysroot
  "\"/vctoolsdir:${FOC_MSVC_TOOLS_DIR}\" \"/winsdkdir:${FOC_WINSDK_DIR}\" /winsdkversion:${FOC_WINSDK_VERSION}")

if(FOC_ARCH STREQUAL "arm64ec")
  # MSVC's ARM64 cross compiler in ARM64EC mode. It reads headers from INCLUDE in a
  # developer prompt; here they are given explicitly, as external (warning-free).
  set(CMAKE_CXX_COMPILER "${FOC_MSVC_TOOLS_DIR}/bin/Hostx64/arm64/cl.exe")
  if(NOT EXISTS "${CMAKE_CXX_COMPILER}")
    message(FATAL_ERROR "MSVC ARM64 compiler not found; install the 'MSVC ARM64/ARM64EC build tools' component")
  endif()
  set(_foc_sdk_include "${FOC_WINSDK_DIR}/Include/${FOC_WINSDK_VERSION}")
  set(_foc_cc_flags "/arm64EC /external:W0")
  foreach(_dir IN ITEMS
      "${FOC_MSVC_TOOLS_DIR}/include"
      "${_foc_sdk_include}/ucrt"
      "${_foc_sdk_include}/um"
      "${_foc_sdk_include}/shared"
      "${_foc_sdk_include}/winrt")
    string(APPEND _foc_cc_flags " /external:I \"${_dir}\"")
  endforeach()
  set(CMAKE_CXX_FLAGS_INIT "${_foc_cc_flags}")
  string(APPEND _foc_ld_sysroot " /machine:arm64ec")
  set(CMAKE_STATIC_LINKER_FLAGS_INIT "/machine:arm64ec")
else()
  set(CMAKE_C_COMPILER "${FOC_LLVM_ROOT}/bin/clang-cl.exe")
  set(CMAKE_CXX_COMPILER "${FOC_LLVM_ROOT}/bin/clang-cl.exe")
  set(CMAKE_C_COMPILER_TARGET "${_foc_triple}")
  set(CMAKE_CXX_COMPILER_TARGET "${_foc_triple}")
  # clang-cl takes these as separate arguments (lld-link as /name:value).
  set(_foc_cc_sysroot
    "/vctoolsdir \"${FOC_MSVC_TOOLS_DIR}\" /winsdkdir \"${FOC_WINSDK_DIR}\" /winsdkversion ${FOC_WINSDK_VERSION}")
  set(CMAKE_C_FLAGS_INIT "${_foc_cc_sysroot}")
  set(CMAKE_CXX_FLAGS_INIT "${_foc_cc_sysroot}")
endif()

set(CMAKE_EXE_LINKER_FLAGS_INIT "${_foc_ld_sysroot}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_foc_ld_sysroot}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_foc_ld_sysroot}")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
