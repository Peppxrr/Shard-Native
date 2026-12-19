add_library(shard_shared STATIC
  src/settings.cpp
  src/settings_store.cpp
  src/rpc.cpp
  src/events.cpp
  src/duration.cpp
  src/paths.cpp
  src/replay_policy.cpp
  src/storage_policy.cpp
  src/clip_saves.cpp
  src/recording_priority.cpp
  src/theme_validation.cpp
  src/library_import.cpp
  src/library.cpp
  src/storage_watchdog.cpp
)

target_include_directories(shard_shared PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(shard_shared PUBLIC nlohmann_json::nlohmann_json unofficial::sqlite3::sqlite3)
target_compile_features(shard_shared PUBLIC cxx_std_20)

add_executable(shard_shared_tests
  tests/test_main.cpp
  tests/test_settings.cpp
  tests/test_policies.cpp
  tests/test_themes.cpp
  tests/test_library.cpp
)
target_link_libraries(shard_shared_tests PRIVATE shard_shared)
target_compile_definitions(shard_shared_tests PRIVATE
  SHARD_SHARED_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  SHARD_REPO_ROOT="${CMAKE_SOURCE_DIR}"
)
if(WIN32)
  target_compile_definitions(shard_shared_tests PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
add_test(NAME shard_shared_tests COMMAND shard_shared_tests)
