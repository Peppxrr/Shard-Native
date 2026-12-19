# End-to-end tests: a real shardcore in a temporary folder captures a test game.
add_executable(shard_scenario_game scenario_game.cpp)
shard_enable_warnings(shard_scenario_game)
target_compile_features(shard_scenario_game PRIVATE cxx_std_20)
target_compile_definitions(shard_scenario_game PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_link_libraries(shard_scenario_game PRIVATE d3d11 dxgi ole32 user32)

add_executable(shard_gpu_stress_fixture WIN32 ../gpu_stress_fixture.cpp)
target_compile_features(shard_gpu_stress_fixture PRIVATE cxx_std_20)
target_compile_definitions(shard_gpu_stress_fixture PRIVATE NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(shard_gpu_stress_fixture PRIVATE d3d11 dxgi d3dcompiler user32)

add_executable(shard_scenario_tests scenario_tests.cpp core_process.cpp media_file.cpp)
shard_enable_warnings(shard_scenario_tests)
shard_use_utf8_code_page(shard_scenario_tests)
target_compile_features(shard_scenario_tests PRIVATE cxx_std_20)
target_compile_definitions(shard_scenario_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(shard_scenario_tests PRIVATE FFmpeg::Shard ixwebsocket::ixwebsocket nlohmann_json::nlohmann_json user32 powrprof)
shard_copy_ffmpeg_runtime(shard_scenario_tests)
add_dependencies(shard_scenario_tests shardcore shard_scenario_game shard_gpu_stress_fixture)

# One at a time, and never next to another test that uses the GPU.
foreach(scenario states saves continuity settings crash quit late stress swap)
  add_test(NAME shard_scenario_${scenario}
    COMMAND shard_scenario_tests ${scenario} $<TARGET_FILE:shardcore> $<TARGET_FILE_DIR:shard_scenario_game>)
  set_tests_properties(shard_scenario_${scenario} PROPERTIES RUN_SERIAL ON SKIP_RETURN_CODE 77 TIMEOUT 180 LABELS "gpu;scenario")
endforeach()
