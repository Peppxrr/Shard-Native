# Tests of the Game Capture hook client. The live tests hook only the
# shard_hook_fixture_* programs they start themselves.
include("${CMAKE_SOURCE_DIR}/core/tools/graphics-offsets/x86_executable.cmake")

add_executable(shard_hook_tests hook_unit_tests.cpp)
shard_enable_warnings(shard_hook_tests)
target_link_libraries(shard_hook_tests PRIVATE shard_core_hook)
add_test(NAME shard_hook_tests COMMAND shard_hook_tests "${SHARD_HOOK_STAGE_DIR}")

add_executable(shard_hook_protocol_tests hook_protocol_tests.cpp)
shard_enable_warnings(shard_hook_protocol_tests)
target_link_libraries(shard_hook_protocol_tests PRIVATE shard_core_hook)
add_test(NAME shard_hook_protocol_tests COMMAND shard_hook_protocol_tests "${SHARD_HOOK_STAGE_DIR}")
set_tests_properties(shard_hook_protocol_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

add_executable(shard_hook_live_test hook_live_test.cpp)
shard_enable_warnings(shard_hook_live_test)
target_link_libraries(shard_hook_live_test PRIVATE shard_core_hook)

set(_fixture_dir "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
function(shard_hook_fixture api)
  set(target shard_hook_fixture_${api})
  add_executable(${target} fixtures/fixture_${api}.cpp)
  shard_enable_warnings(${target})
  target_link_libraries(${target} PRIVATE shard_core_options user32 gdi32 ${ARGN})
  add_dependencies(shard_hook_live_test ${target})
endfunction()
shard_hook_fixture(d3d11 d3d11 dxgi)
shard_hook_fixture(d3d12 d3d12 dxgi)
shard_hook_fixture(d3d9 d3d9)
shard_hook_fixture(opengl opengl32)

if(SHARD_X86_COMPILER)
  function(shard_hook_fixture_x86 api)
    shard_add_x86_executable(shard_hook_fixture_${api}_x86
      OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shard_hook_fixture_${api}_x86.exe"
      SOURCES "${_fixture_dir}/fixture_${api}.cpp"
      DEPENDS "${_fixture_dir}/fixture.h"
      LIBS user32 gdi32 ${ARGN})
    add_dependencies(shard_hook_live_test shard_hook_fixture_${api}_x86)
  endfunction()
  shard_hook_fixture_x86(d3d11 d3d11 dxgi)
  shard_hook_fixture_x86(d3d9 d3d9)
  shard_hook_fixture_x86(d3d8)
endif()

# shard_hook_live(<test name> <fixture> <api> [option...]), see hook_live_test.cpp.
function(shard_hook_live name fixture api)
  add_test(NAME shard_hook_live_${name} COMMAND shard_hook_live_test "${SHARD_HOOK_STAGE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/shard_hook_fixture_${fixture}.exe" ${api} ${ARGN})
  # One at a time: they measure how long attaching takes. 77: no GPU, API or
  # format.
  set_tests_properties(shard_hook_live_${name} PROPERTIES RESOURCE_LOCK shard_hook_live SKIP_RETURN_CODE 77 TIMEOUT 120)
endfunction()
shard_hook_live(d3d11 d3d11 d3d11 lifecycle)
shard_hook_live(d3d11_memory d3d11 d3d11 lifecycle force-memory)
shard_hook_live(d3d11_bgra_blt d3d11 d3d11 fixture:bgra8 fixture:blt)
shard_hook_live(d3d11_rgb10_sdr d3d11 d3d11 fixture:rgb10)
shard_hook_live(d3d11_rgb10_hdr d3d11 d3d11 fixture:rgb10 pq)
shard_hook_live(d3d11_fp16 d3d11 d3d11 fixture:fp16 scrgb)
shard_hook_live(d3d11_borderless d3d11 d3d11 fixture:borderless)
shard_hook_live(d3d11_minimized d3d11 d3d11 minimized)
shard_hook_live(d3d12 d3d12 d3d12 lifecycle)
shard_hook_live(d3d12_fp16 d3d12 d3d12 fixture:fp16 scrgb)
shard_hook_live(d3d9 d3d9 d3d9 lifecycle)
# No shared-memory variant: the signed hook announces a Direct3D 9 memory
# capture but never copies into it (d3d9_capture() tests the handle that only a
# shared texture has).
shard_hook_live(d3d9ex d3d9 d3d9 fixture:ex)
shard_hook_live(opengl opengl opengl lifecycle)
if(SHARD_X86_COMPILER)
  shard_hook_live(d3d11_x86 d3d11_x86 d3d11 lifecycle)
  shard_hook_live(d3d9_x86 d3d9_x86 d3d9 lifecycle)
  shard_hook_live(d3d8_x86 d3d8_x86 d3d8 memory lifecycle)
endif()
