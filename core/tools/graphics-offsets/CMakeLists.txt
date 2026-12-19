# get-graphics-offsets64.exe and get-graphics-offsets32.exe. Sets
# SHARD_HOOK_OFFSETS_TARGETS and the programs' paths SHARD_HOOK_OFFSETS64/32
# for the caller.
include("${CMAKE_CURRENT_SOURCE_DIR}/x86_executable.cmake")

add_executable(shard_graphics_offsets64 graphics_offsets.cpp)
shard_enable_warnings(shard_graphics_offsets64)
set_target_properties(shard_graphics_offsets64 PROPERTIES
  OUTPUT_NAME get-graphics-offsets64
  RUNTIME_OUTPUT_DIRECTORY "${SHARD_HOOK_STAGE_DIR}"
  # Runs on its own, so it carries its C runtime.
  MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_compile_definitions(shard_graphics_offsets64 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(shard_graphics_offsets64 PRIVATE user32)
set(_targets shard_graphics_offsets64)
set(_offsets32 "")

if(SHARD_X86_COMPILER)
  shard_add_x86_executable(shard_graphics_offsets32
    OUTPUT "${SHARD_HOOK_STAGE_DIR}/get-graphics-offsets32.exe"
    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/graphics_offsets.cpp"
    LIBS user32)
  list(APPEND _targets shard_graphics_offsets32)
  set(_offsets32 "${SHARD_HOOK_STAGE_DIR}/get-graphics-offsets32.exe")
else()
  # Without it no 32-bit game can be hooked, which nobody would notice in a
  # release. Only a Debug build may do without.
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_severity WARNING)
  else()
    set(_severity FATAL_ERROR)
  endif()
  message(${_severity} "get-graphics-offsets32.exe cannot be built: no x86 compiler and libraries next to "
    "${CMAKE_CXX_COMPILER}. Install the MSVC x64/x86 build tools and configure in their developer environment.")
endif()
set(SHARD_HOOK_OFFSETS_TARGETS ${_targets} PARENT_SCOPE)
set(SHARD_HOOK_OFFSETS64 "${SHARD_HOOK_STAGE_DIR}/get-graphics-offsets64.exe" PARENT_SCOPE)
set(SHARD_HOOK_OFFSETS32 "${_offsets32}" PARENT_SCOPE)
