# Tests of pure portable logic. Subsystem tests live in tests/<subsystem>/ with
# their own CMakeLists.txt, added from the subsystem's library directory.
function(shard_core_test name)
  cmake_parse_arguments(ARG "" "" "SOURCES;LIBS" ${ARGN})
  add_executable(${name} ${ARG_SOURCES})
  target_link_libraries(${name} PRIVATE shard_core_options ${ARG_LIBS})
  add_test(NAME ${name} COMMAND ${name})
endfunction()

shard_core_test(shard_tests
  SOURCES test_main.cpp ../src/game_registry.cpp ../src/launchers.cpp ../src/detector.cpp ../src/game_session.cpp)
shard_core_test(shard_capture_resilience_tests SOURCES capture_resilience_test.cpp)
shard_core_test(shard_audio_isolation_tests
  SOURCES audio_isolation_test.cpp LIBS shard_core_audio)
shard_core_test(shard_perf_tests SOURCES perf_analysis_test.cpp ../src/gpu_engines.cpp)
shard_core_test(shard_priority_tests SOURCES priority_policy_test.cpp ../src/priority_runtime.cpp)
shard_core_test(shard_save_queue_tests SOURCES save_queue_test.cpp)
add_subdirectory(linux) # portable parts of the Linux code, on every platform
if(WIN32)
  # The supervisor that wraps shardcore, run against a small fixture.
  add_executable(shard_process_supervisor_fixture process_supervisor_fixture.cpp)
  target_link_libraries(shard_process_supervisor_fixture PRIVATE shard_core_options)
  shard_core_test(shard_process_supervisor_tests SOURCES process_supervisor_test.cpp)
  add_dependencies(shard_process_supervisor_tests shard_process_supervisor_fixture)
  set_tests_properties(shard_process_supervisor_tests PROPERTIES
    ENVIRONMENT "SHARD_SUPERVISOR_FIXTURE=$<TARGET_FILE:shard_process_supervisor_fixture>")
  add_subdirectory(video)
  add_subdirectory(scenario)
endif()
