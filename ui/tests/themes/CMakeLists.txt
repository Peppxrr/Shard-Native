function(shard_add_theme_test name)
  add_executable(${name} ${ARGN})
  target_include_directories(${name} PRIVATE "${CMAKE_SOURCE_DIR}/shared/tests" "${CMAKE_SOURCE_DIR}/ui/tests")
  target_link_libraries(${name} PRIVATE shard_ui_themes FFmpeg::Shard)
  target_compile_definitions(${name} PRIVATE SHARD_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  if(WIN32)
    target_compile_definitions(${name} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  endif()
  shard_copy_ffmpeg_runtime(${name})
  shard_use_utf8_code_page(${name})
  shard_enable_warnings(${name})
endfunction()

# Theme discovery, translation and files, without a window.
shard_add_theme_test(shard_ui_themes_tests
  cpu_time.cpp
  fake_transport.h
  loopback_server.cpp
  loopback_server.h
  test_files.cpp
  test_main.cpp
  test_store.cpp
  test_svg.cpp
  test_transport.cpp
  test_translator.cpp
)
target_link_libraries(shard_ui_themes_tests PRIVATE lunasvg::lunasvg)
add_test(NAME shard_ui_themes_tests COMMAND shard_ui_themes_tests)

# Themes in the running app, drawn on the CPU without a window.
shard_add_theme_test(shard_ui_theme_app_tests
  app_main.cpp
  app_tests.h
  cpu_time.cpp
  test_builtin.cpp
  test_engine.cpp
  test_popovers.cpp
)
target_link_libraries(shard_ui_theme_app_tests PRIVATE shard_ui_app)
add_test(NAME shard_ui_theme_app_tests COMMAND shard_ui_theme_app_tests)
add_test(NAME shard_ui_theme_narrow_tests COMMAND shard_ui_theme_app_tests --narrow)
