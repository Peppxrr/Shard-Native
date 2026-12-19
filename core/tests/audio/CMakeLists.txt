# Audio engine tests and the capture probe. The mixer, engine and encoder tests
# need no audio hardware; the WASAPI test skips (77) without an output device.
function(shard_audio_executable name)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE shard_core_audio FFmpeg::Shard)
  shard_enable_warnings(${name})
  shard_copy_ffmpeg_runtime(${name})
endfunction()

shard_audio_executable(shard_audio_mixer_tests audio_mixer_test.cpp)
add_test(NAME shard_audio_mixer_tests COMMAND shard_audio_mixer_tests)

shard_audio_executable(shard_aac_encoder_tests aac_encoder_test.cpp)
add_test(NAME shard_aac_encoder_tests COMMAND shard_aac_encoder_tests)

shard_audio_executable(shard_audio_engine_tests audio_engine_test.cpp)
add_test(NAME shard_audio_engine_tests COMMAND shard_audio_engine_tests)
set_tests_properties(shard_audio_engine_tests PROPERTIES RUN_SERIAL ON TIMEOUT 120) # measures real time

# Records with the real devices and prints timing statistics; not a test.
shard_audio_executable(shard_audio_probe audio_probe.cpp)

if(WIN32)
  # Two executables, because application rows are matched by executable name.
  foreach(tone IN ITEMS shard_audio_tone_a shard_audio_tone_b)
    add_executable(${tone} windows/tone_player.cpp)
    target_link_libraries(${tone} PRIVATE shard_core_options ole32 uuid)
    shard_enable_warnings(${tone})
  endforeach()

  shard_audio_executable(shard_audio_wasapi_tests windows/wasapi_test.cpp)
  target_include_directories(shard_audio_wasapi_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  add_dependencies(shard_audio_wasapi_tests shard_audio_tone_a shard_audio_tone_b)
  add_test(NAME shard_audio_wasapi_tests COMMAND shard_audio_wasapi_tests)
  set_tests_properties(shard_audio_wasapi_tests PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL ON TIMEOUT 60)
endif()
