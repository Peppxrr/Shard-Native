add_executable(test_export test_export.cpp)
target_link_libraries(test_export PRIVATE shard_export_engine shard_media_fixture)
shard_enable_warnings(test_export)
shard_copy_ffmpeg_runtime(test_export)
# The client starts the real worker.
add_dependencies(test_export shard-export)
add_test(NAME test_export COMMAND test_export $<TARGET_FILE:shard-export>)
set_tests_properties(test_export PROPERTIES LABELS export TIMEOUT 600 RUN_SERIAL TRUE)
