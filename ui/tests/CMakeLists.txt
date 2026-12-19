# Runs without a window, on the CPU rasteriser.
add_executable(shard_ui_runtime_tests test_runtime.cpp test_placement.cpp test_widgets.cpp)
add_test(NAME shard_ui_runtime_tests COMMAND shard_ui_runtime_tests)
# Opens real windows on the graphics card.
add_executable(shard_ui_window_tests test_window.cpp)
add_test(NAME shard_ui_window_tests COMMAND shard_ui_window_tests)
set_tests_properties(shard_ui_window_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 RUN_SERIAL ON LABELS gpu)
# The real app with the real capture service, opened and closed once.
if(TARGET shardcore)
  foreach(way window minimized)
    add_test(NAME shard_app_run_${way} COMMAND "${CMAKE_COMMAND}" "-DAPP=$<TARGET_FILE:shard>"
      "-DARGS=$<$<STREQUAL:${way},minimized>:--minimized>" -P "${CMAKE_CURRENT_SOURCE_DIR}/app_run.cmake")
    set_tests_properties(shard_app_run_${way} PROPERTIES TIMEOUT 90 RUN_SERIAL ON LABELS gpu)
  endforeach()
endif()

if(SHARD_UI_USE_SOURCE_ASSETS)
  target_compile_definitions(shard_ui_runtime_tests PRIVATE SHARD_TEST_DEV) # --dev is there
endif()
if(SHARD_UI_SDL_WINDOW)
  target_compile_definitions(shard_ui_window_tests PRIVATE SHARD_UI_SDL_WINDOW)
elseif(WIN32)
  target_link_libraries(shard_ui_window_tests PRIVATE imm32)
endif()

foreach(target shard_ui_runtime_tests shard_ui_window_tests)
  target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/shared/tests")
  target_link_libraries(${target} PRIVATE shard_ui_widgets FFmpeg::Shard)
  # Also in a build whose app reads the assets next to itself (SHARD_UI_USE_SOURCE_ASSETS=OFF).
  target_compile_definitions(${target} PRIVATE SHARD_TEST_ASSETS="${CMAKE_SOURCE_DIR}/ui/assets")
  if(WIN32)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
  endif()
  shard_enable_warnings(${target})
  shard_copy_ffmpeg_runtime(${target})
endforeach()
