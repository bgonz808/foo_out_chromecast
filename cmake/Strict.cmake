# Strict diagnostics for first-party code: `foc_strict` is linked by every project
# target; third-party code (the foobar2000 SDK) never sees it.
#
# clang-cl (x86, x64) carries the full policy: -Weverything, thread-safety and
# lifetime analysis, clang-tidy and the Clang Static Analyzer.
# MSVC (ARM64EC only, see CMakeLists.txt) compiles the same sources at /W4 /WX; the
# clang-only analyses have already run on them in the other two builds.

add_library(foc_strict INTERFACE)

target_compile_definitions(foc_strict INTERFACE
  UNICODE
  _UNICODE
  NOMINMAX
  _WIN32_WINNT=0x0A00
  # Bounds-checked operator[] / iterators in the MSVC STL, also in Release: this is
  # network-facing code, the cost is negligible next to socket I/O.
  _MSVC_STL_HARDENING=1)

target_compile_options(foc_strict INTERFACE /W4 /WX /permissive- /utf-8)

if(FOC_COMPILER_IS_CLANG_CL)
  # Start from every diagnostic clang has and subtract only what cannot apply; each
  # exclusion states why. New warnings in future LLVM releases are picked up
  # automatically.
  target_compile_options(foc_strict INTERFACE
    -Weverything
    # --- language-version compatibility noise: we target C++20 on purpose.
    -Wno-c++98-compat
    -Wno-c++98-compat-pedantic
    -Wno-c++20-compat
    -Wno-pre-c++20-compat-pedantic
    # --- layout/ABI trivia with no correctness signal.
    -Wno-padded
    -Wno-weak-vtables
    # --- foobar2000 services register through static factory objects by design.
    -Wno-global-constructors
    -Wno-exit-time-destructors
    # --- contradicts -Wcovered-switch-default; we want exhaustive enum switches
    #     without a default so that adding an enumerator is a compile error.
    -Wno-switch-default
    # --- fires on every Win32 API call that takes pointer + length; raw-buffer use is
    #     confined to the OS boundary and policed there by clang-tidy's
    #     cppcoreguidelines-pro-bounds-* checks instead.
    -Wno-unsafe-buffer-usage
    -Wno-unsafe-buffer-usage-in-libc-call
    # --- new in LLVM 23 and not yet reliable: reports `out.push_back(x)` in a loop as
    #     "parameter 'out' is invalidated ... later used", mistaking the container for
    #     the references into it. The rest of -Wlifetime-safety stays on.
    -Wno-lifetime-safety-invalidation
    # --- experimental; demands `requires(!mutex)` on every transitive caller,
    #     including for private mutexes a caller cannot name. Public entry points
    #     carry locks_excluded annotations instead.
    -Wno-thread-safety-negative
    # --- optimisation hint ("copy not elided on return"), not a correctness
    #     diagnostic; obeying it means contorting early-return code.
    -Wno-nrvo)
else()
  target_compile_options(foc_strict INTERFACE
    # Standard-conforming preprocessor, as clang has it.
    /Zc:preprocessor
    /Zc:__cplusplus)
endif()

if(FOC_ENABLE_CLANG_TIDY)
  find_program(FOC_CLANG_TIDY clang-tidy HINTS "${FOC_LLVM_ROOT}/bin" NO_DEFAULT_PATH REQUIRED)
  # Config comes from .clang-tidy; WarningsAsErrors there makes findings fail the build.
  #
  # `-p` makes clang-tidy take each file's command from compile_commands.json.
  # Without it CMake appends the compiler command line after `--`, and clang-tidy
  # then discards MSVC-style `/flags` (it mistakes them for input paths) - including
  # /EHsc, so the code would be analysed with exceptions disabled.
  #
  # It analyzes a file once for every command listed for it, and a build of several
  # configurations lists each file once per configuration: the same work over again.
  list(LENGTH CMAKE_CONFIGURATION_TYPES _configurations)
  if(_configurations GREATER 1)
    message(FATAL_ERROR "clang-tidy would analyze every file ${_configurations} times; use the `check` preset")
  endif()
  set(FOC_CLANG_TIDY_COMMAND "${FOC_CLANG_TIDY}" "--quiet" "-p" "${CMAKE_BINARY_DIR}")
endif()

# Apply the full first-party policy to a target.
function(foc_first_party target)
  target_link_libraries(${target} PRIVATE foc_strict)
  if(FOC_ENABLE_CLANG_TIDY)
    set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${FOC_CLANG_TIDY_COMMAND}")
  endif()
endfunction()
