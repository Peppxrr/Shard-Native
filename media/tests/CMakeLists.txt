# Generated clips, also used by the export tests.
add_library(shard_media_fixture STATIC fixture.cpp)
target_include_directories(shard_media_fixture PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/shared/tests")
target_link_libraries(shard_media_fixture PUBLIC shard_media_internal)
shard_enable_warnings(shard_media_fixture)

function(shard_add_media_test name)
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE shard_media_fixture)
  shard_enable_warnings(${name})
  shard_copy_ffmpeg_runtime(${name})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
endfunction()

shard_add_media_test(test_timeline)
shard_add_media_test(test_reader)
shard_add_media_test(test_player)
if(WIN32)
  target_link_libraries(test_player PRIVATE d3d11)
endif()
set_tests_properties(test_timeline test_reader test_player PROPERTIES LABELS media)
# It compares picture and sound against the clock, so it needs the CPU.
set_tests_properties(test_player PROPERTIES RUN_SERIAL TRUE)
