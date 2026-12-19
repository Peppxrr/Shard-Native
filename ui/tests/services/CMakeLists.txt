find_package(ZLIB REQUIRED)

add_executable(shard_ui_services_tests
  test_main.cpp
  fake_core.cpp
  test_app.cpp
  test_capture.cpp
  test_core.cpp
  test_desktop.cpp
  test_diagnostics.cpp
  test_facade.cpp
  test_hotkeys.cpp
  test_library.cpp
  test_own_files.cpp
  test_settings.cpp
)
target_include_directories(shard_ui_services_tests PRIVATE "${CMAKE_SOURCE_DIR}/shared/tests")
target_link_libraries(shard_ui_services_tests PRIVATE shard_ui_services Threads::Threads)
if(WIN32)
  target_compile_definitions(shard_ui_services_tests PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX
    UNICODE _UNICODE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
endif()
target_link_libraries(shard_ui_services_tests PRIVATE FFmpeg::Shard ixwebsocket::ixwebsocket
  ZLIB::ZLIB)
if(WIN32)
  target_link_libraries(shard_ui_services_tests PRIVATE advapi32 user32)
endif()
shard_copy_ffmpeg_runtime(shard_ui_services_tests)
shard_use_utf8_code_page(shard_ui_services_tests)
# One suite runs the real core against temporary folders.
add_dependencies(shard_ui_services_tests shardcore)
target_compile_definitions(shard_ui_services_tests PRIVATE SHARD_CORE_EXE="$<TARGET_FILE:shardcore>"
  SHARD_UI_ASSETS="${CMAKE_SOURCE_DIR}/ui/assets")
shard_enable_warnings(shard_ui_services_tests)
add_test(NAME shard_ui_services_tests COMMAND shard_ui_services_tests)
