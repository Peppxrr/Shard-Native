# Replay ring, recorder and MP4 muxing.
add_library(shard_core_replay STATIC
  bitstream.cpp
  clip.cpp
  packet_store.cpp
  replay_ring.cpp
  ../record/media_file.cpp
  ../record/mp4_writer.cpp
  ../record/recorder.cpp
)
shard_enable_warnings(shard_core_replay)
# shard_core_game provides interactiveUserCanWrite() (priority_task.h).
target_link_libraries(shard_core_replay PUBLIC shard_core_base PRIVATE shard_core_game FFmpeg::Shard)

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/replay" "${CMAKE_CURRENT_BINARY_DIR}/tests")
