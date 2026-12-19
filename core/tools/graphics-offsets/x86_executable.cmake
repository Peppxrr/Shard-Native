# 32-bit helper executables from the 64-bit build.
#
# CMake has one target architecture per build tree. The few 32-bit programs are
# single small files, so they are compiled directly with the x86 compiler of the
# same toolset instead of through a second build tree.
#
# SHARD_X86_COMPILER is empty when that compiler or its libraries are missing.
set(SHARD_X86_COMPILER "")
set(SHARD_X86_LIB "")
if(MSVC AND CMAKE_CXX_COMPILER MATCHES "[\\/]x64[\\/]cl\\.exe$")
  string(REGEX REPLACE "x64([\\/]cl\\.exe)$" "x86\\1" _x86_compiler "${CMAKE_CXX_COMPILER}")
  # The developer environment lists the x64 library directories in LIB. Kept in
  # the cache because later reconfigures may run without that environment.
  if(DEFINED ENV{LIB})
    string(REGEX REPLACE "([\\/])[xX]64(;|$)" "\\1x86\\2" _x86_lib "$ENV{LIB}")
    set(SHARD_X86_LIB_DIRS "${_x86_lib}" CACHE INTERNAL "x86 library directories")
  endif()
  set(_x86_libraries_found FALSE)
  foreach(directory IN LISTS SHARD_X86_LIB_DIRS)
    if(EXISTS "${directory}/libcmt.lib")
      set(_x86_libraries_found TRUE)
    endif()
  endforeach()
  if(EXISTS "${_x86_compiler}" AND _x86_libraries_found)
    set(SHARD_X86_COMPILER "${_x86_compiler}")
    # A semicolon in a command would split the argument.
    string(REPLACE ";" "$<SEMICOLON>" SHARD_X86_LIB "${SHARD_X86_LIB_DIRS}")
  endif()
endif()

# shard_add_x86_executable(<target> OUTPUT <exe> SOURCES <cpp>... [DEPENDS <header>...] [LIBS <lib>...])
function(shard_add_x86_executable target)
  cmake_parse_arguments(ARG "" "OUTPUT" "SOURCES;DEPENDS;LIBS" ${ARGN})
  set(objects "${CMAKE_CURRENT_BINARY_DIR}/${target}.dir")
  file(MAKE_DIRECTORY "${objects}")
  list(TRANSFORM ARG_LIBS APPEND ".lib")
  add_custom_command(OUTPUT "${ARG_OUTPUT}"
    COMMAND "${CMAKE_COMMAND}" -E env "LIB=${SHARD_X86_LIB}" "${SHARD_X86_COMPILER}" /nologo /std:c++20 /O2 /MT /W4 /EHsc
      /utf-8 /permissive- /Zc:__cplusplus /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_WIN32_WINNT=0x0A00 ${ARG_SOURCES}
      "/Fo${objects}/" "/Fe${ARG_OUTPUT}" /link /MACHINE:X86 /INCREMENTAL:NO ${ARG_LIBS}
    DEPENDS ${ARG_SOURCES} ${ARG_DEPENDS}
    COMMENT "Building 32-bit ${target}"
    VERBATIM)
  add_custom_target(${target} ALL DEPENDS "${ARG_OUTPUT}")
endfunction()
