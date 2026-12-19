add_executable(shard_ui_update_tests
  test_main.cpp
  test_controller.cpp
  test_migration.cpp
  test_service.cpp
  test_storage.cpp
  test_velopack.cpp
  test_view.cpp)
target_link_libraries(shard_ui_update_tests PRIVATE shard_ui_update)
target_include_directories(shard_ui_update_tests PRIVATE "${CMAKE_SOURCE_DIR}/shared/tests")
shard_enable_warnings(shard_ui_update_tests)
if(WIN32)
  target_sources(shard_ui_update_tests PRIVATE test_windows.cpp)
  target_compile_definitions(shard_ui_update_tests PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE
    _UNICODE)
  target_link_libraries(shard_ui_update_tests PRIVATE ws2_32 advapi32 ole32)
endif()
add_test(NAME shard_ui_update_tests COMMAND shard_ui_update_tests)
set_tests_properties(shard_ui_update_tests PROPERTIES TIMEOUT 120)

# Packaged and updated for real by scripts/test-update-roundtrip.ps1.
add_executable(shard_update_fixture update_fixture.cpp)
target_link_libraries(shard_update_fixture PRIVATE shard_ui_update)
shard_enable_warnings(shard_update_fixture)
if(WIN32)
  target_compile_definitions(shard_update_fixture PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
