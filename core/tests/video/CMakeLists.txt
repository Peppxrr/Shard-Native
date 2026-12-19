# Compositor, frame pacing and encoder tests on the real GPU. They skip (exit
# code 77) on machines without a hardware adapter.
shard_core_test(shard_video_pipeline_tests
  SOURCES video_pipeline_test.cpp
  LIBS shard_core_video shard_core_game FFmpeg::Shard)
set_tests_properties(shard_video_pipeline_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180 LABELS gpu)
shard_copy_ffmpeg_runtime(shard_video_pipeline_tests)
