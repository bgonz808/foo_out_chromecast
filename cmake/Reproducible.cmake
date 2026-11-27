# Reproducible builds + PDBs for every target (first- and third-party alike).
#
#  * /Brepro (compile): no timestamps in COFF objects; __DATE__/__TIME__ become constants.
#  * /Brepro (link):    PE timestamp and PDB GUID derive from a content hash.
#  * path remapping:    absolute source/build paths never reach __FILE__ or debug info,
#                       so the checkout location does not change the output.
#  * no command line:   compilers like to record their full command line in debug
#                       info; it is full of absolute paths, so it is left out.
#  * /PDBSOURCEPATH:    lld-link records object and library names relative to a fixed
#                       root instead of the build directory.
#  * /PDBALTPATH:       the image records only the PDB file name, not its build path.
#  * /INCREMENTAL:NO:   incremental linking pads the image non-deterministically.
#
# cmake/CheckReproducible.cmake verifies all of this by rebuilding in another directory.

add_compile_options(/Brepro)

if(FOC_COMPILER_IS_CLANG_CL)
  add_compile_options(
    "/clang:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=."
    "/clang:-ffile-prefix-map=${CMAKE_BINARY_DIR}=build"
    "/clang:-fdebug-compilation-dir=."
    /clang:-gno-codeview-command-line
    -Wdate-time)
else()
  # MSVC spells the remapping /pathmap and wants native path separators.
  file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" _foc_native_source_dir)
  file(TO_NATIVE_PATH "${CMAKE_BINARY_DIR}" _foc_native_binary_dir)
  add_compile_options(
    "/pathmap:${_foc_native_binary_dir}=build"
    "/pathmap:${_foc_native_source_dir}=."
    /experimental:deterministic)
endif()

# The linker is lld-link for every architecture (see cmake/toolchain.cmake).
add_link_options(
  /Brepro
  /INCREMENTAL:NO
  /DEBUG:FULL
  "/PDBSOURCEPATH:."
  # /DEBUG turns these off by default; keep optimised images tight.
  "$<$<NOT:$<CONFIG:Debug>>:/OPT:REF>"
  "$<$<NOT:$<CONFIG:Debug>>:/OPT:ICF>")

# Static archives: llvm-lib writes deterministic archives by default (zeroed
# timestamps and ids); nothing to add.

# Give `target` a PDB whose embedded reference is just "<name>.pdb".
function(foc_reproducible_pdb target)
  target_link_options(${target} PRIVATE "/PDBALTPATH:$<TARGET_FILE_BASE_NAME:${target}>.pdb")
endfunction()

# Exploit mitigations shared by every binary we link.
function(foc_harden target)
  target_compile_options(${target} PRIVATE /GS /guard:cf)
  target_link_options(${target} PRIVATE /guard:cf /DYNAMICBASE /NXCOMPAT)
  if(NOT FOC_ARCH STREQUAL "arm64ec")
    # CET shadow stacks are an x86/x64 CPU feature.
    target_link_options(${target} PRIVATE /CETCOMPAT)
  endif()
  if(NOT FOC_ARCH STREQUAL "x86")
    target_link_options(${target} PRIVATE /HIGHENTROPYVA)
  endif()
endfunction()
