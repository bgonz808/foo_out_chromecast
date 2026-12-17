# Run at the start of every build (cmake/OutsideHeaders.cmake says why):
#
#   cmake -DDIR=<build>/outside -P cmake/WatchOutside.cmake
#
# read.txt   the headers not ours that the compiler reads for our files, with a digest of each
# stamp/foc_outside.h   written when one of those, the compiler or the linker is no longer what it was:
#            everything is compiled again. Not when our files only start to read one more. Always the same
#            text, only its date is new: the precompiled headers include it, and nothing of this machine
#            may get into what is built.
cmake_minimum_required(VERSION 3.29)
include("${DIR}/settings.cmake")

# ---------------------------------------------------------------- what is asked for
# By our files, and by those of the foobar2000 SDK that are built here.
set(_sdk "${ROOT}/third_party/foobar2000-sdk")
file(GLOB_RECURSE _askers "${ROOT}/src/*.cpp" "${ROOT}/src/*.h" "${ROOT}/tests/*.cpp" "${ROOT}/tests/*.h")
file(GLOB _sdk_askers "${_sdk}/pfc/*.cpp" "${_sdk}/foobar2000/SDK/*.cpp")
set(_includes "")
foreach(_file IN LISTS _askers _sdk_askers)
  file(STRINGS "${_file}" _lines REGEX "^[ \t]*#[ \t]*include[ \t]*<")
  list(APPEND _includes ${_lines})
endforeach()
list(TRANSFORM _includes REPLACE "^[^<]*(<[^>]+>).*" "\\1")
list(SORT _includes)
list(REMOVE_DUPLICATES _includes)
# The order Windows' own need.
list(REMOVE_ITEM _includes "<WinSock2.h>" "<Windows.h>")
list(PREPEND _includes "<WinSock2.h>" "<Windows.h>")
if(CLANG_CL)
  list(REMOVE_ITEM _includes "<arm_neon.h>")  # refuses any other processor
endif()
# (The SDK names some that only other systems have.)
list(TRANSFORM _includes REPLACE "(.+)" "#if __has_include(\\1)\n#include \\1\n#endif")
list(JOIN _includes "\n" _asked)

# ---------------------------------------------------------------- is it all as it was?
# The compiler is also the DLLs beside it: MSVC's cl.exe only starts c1xx.dll and c2.dll. The linker and
# the like are LLVM's for either compiler, so they can change without it.
cmake_path(GET COMPILER PARENT_PATH _bin)
file(GLOB _parts "${_bin}/*.dll")
set(_compiler "${FLAGS}")
foreach(_part IN LISTS COMPILER _parts OTHER_TOOLS)
  file(SIZE "${_part}" _size)
  file(TIMESTAMP "${_part}" _date "%Y-%m-%dT%H:%M:%S" UTC)
  string(APPEND _compiler " ${_part} ${_size} ${_date}")
endforeach()
string(SHA256 _compiler "${_compiler}")
string(SHA256 _asked_digest "${_asked}")

set(_old_asked "")
set(_old_compiler "")
set(_changed "nothing")
if(EXISTS "${DIR}/read.txt" AND EXISTS "${DIR}/stamp/foc_outside.h")
  file(STRINGS "${DIR}/read.txt" _known)
  list(POP_FRONT _known _old_compiler _old_asked)
  if(NOT _old_compiler STREQUAL _compiler)
    set(_changed "the compiler or the linker")
  endif()
  foreach(_line IN LISTS _known)
    string(SUBSTRING "${_line}" 0 64 _digest)
    string(SUBSTRING "${_line}" 65 -1 _path)
    set(_now "gone")
    if(EXISTS "${_path}")
      file(SHA256 "${_path}" _now)
    endif()
    if(NOT _now STREQUAL _digest)
      set(_changed "${_path}")
      break()
    endif()
  endforeach()
else()
  set(_changed "never looked at")
endif()
if(_changed STREQUAL "nothing" AND _old_asked STREQUAL _asked_digest)
  return()
endif()

# ---------------------------------------------------------------- what does the compiler read?
file(WRITE "${DIR}/asked.cpp" "${_asked}\n")
if(CLANG_CL)
  execute_process(
    COMMAND "${COMPILER}" ${FLAGS} "-imsvc${_sdk}" "-imsvc${_sdk}/foobar2000" /clang:-M -- "${DIR}/asked.cpp"
    OUTPUT_VARIABLE _said ERROR_VARIABLE _error RESULT_VARIABLE _result)
  # A makefile rule: "asked.obj: first \<newline> second \<newline> ...", a space in a name as "\ ".
  string(FIND "${_said}" ": " _at)
  math(EXPR _at "${_at} + 2")
  string(SUBSTRING "${_said}" ${_at} -1 _said)
  string(REPLACE "\\ " " " _said "${_said}")
  string(REPLACE "\\" "/" _said "${_said}")
  string(REGEX REPLACE "( /)?\r?\n" ";" _read "${_said}")
else()
  execute_process(
    COMMAND "${COMPILER}" ${FLAGS} "/external:I${_sdk}" "/external:I${_sdk}/foobar2000" /EP
            /sourceDependencies "${DIR}/read.json" "${DIR}/asked.cpp"
    OUTPUT_QUIET ERROR_VARIABLE _error RESULT_VARIABLE _result)
  set(_read "")
  if(_result EQUAL 0)
    file(READ "${DIR}/read.json" _json)
    string(JSON _count LENGTH "${_json}" Data Includes)
    math(EXPR _last "${_count} - 1")
    foreach(_index RANGE ${_last})
      string(JSON _path GET "${_json}" Data Includes ${_index})
      list(APPEND _read "${_path}")
    endforeach()
  endif()
endif()
if(NOT _result EQUAL 0)
  message(FATAL_ERROR "The compiler cannot say which headers it reads for ${DIR}/asked.cpp:\n${_error}")
endif()

# And all of the foobar2000 SDK's: its files include one another by name in many places.
file(GLOB_RECURSE _sdk_headers "${_sdk}/pfc/*.h" "${_sdk}/foobar2000/SDK/*.h" "${_sdk}/foobar2000/shared/*.h")

set(_lines "")
foreach(_path IN LISTS _read _sdk_headers)
  string(STRIP "${_path}" _path)
  if(_path MATCHES "^/?$" OR _path MATCHES "asked\\.cpp$")
    continue()
  endif()
  file(TO_CMAKE_PATH "${_path}" _path)
  file(SHA256 "${_path}" _digest)
  list(APPEND _lines "${_digest} ${_path}")
endforeach()
list(SORT _lines)
list(REMOVE_DUPLICATES _lines)
list(LENGTH _lines _count)
if(_count LESS 100)
  message(FATAL_ERROR "Only ${_count} headers read for ${DIR}/asked.cpp: the compiler's answer was not understood")
endif()
list(JOIN _lines "\n" _text)
if(NOT _changed STREQUAL "nothing")
  message(STATUS "Everything is compiled again: ${_changed} (${_count} headers watched)")
  file(WRITE "${DIR}/stamp/foc_outside.h" "// Newer when a header that is not ours, the compiler or the linker changed (cmake/WatchOutside.cmake).\n")
endif()
# Last: stopped before this, the next build sees the same change again.
file(WRITE "${DIR}/read.txt" "${_compiler}\n${_asked_digest}\n${_text}\n")
