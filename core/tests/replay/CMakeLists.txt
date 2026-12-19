# Replay ring, recorder and MP4 muxing. The tests encode their own material, so
# they need no capture or encoding hardware.
add_library(shard_replay_test_fixture STATIC encode_fixture.cpp decode_fixture.cpp)
shard_enable_warnings(shard_replay_test_fixture)
target_link_libraries(shard_replay_test_fixture PUBLIC shard_core_replay FFmpeg::Shard)
# Once, next to the tests: copying per test would race in a parallel build.
shard_copy_ffmpeg_runtime(shard_replay_test_fixture)

function(shard_replay_test name)
  add_executable(${name} ${ARGN})
  shard_enable_warnings(${name})
  target_link_libraries(${name} PRIVATE shard_replay_test_fixture)
  add_test(NAME ${name} COMMAND ${name})
endfunction()

shard_replay_test(shard_mp4_writer_tests mp4_writer_test.cpp)
shard_replay_test(shard_replay_ring_tests replay_ring_test.cpp)
shard_replay_test(shard_recorder_tests recorder_test.cpp)
shard_replay_test(shard_replay_bench replay_bench.cpp)
