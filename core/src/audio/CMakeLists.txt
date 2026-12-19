# Audio capture, per-application isolation, mixer and AAC encoders.
add_library(shard_core_audio STATIC
  ../audio_isolation.cpp
  aac_encoder.cpp
  audio_engine.cpp
  format_converter.cpp
  isolation_controller.cpp
  mixer.cpp
  sinc_interpolator.cpp
  source_timeline.cpp
  stream_feed.cpp
)
target_link_libraries(shard_core_audio PUBLIC shard_core_base PRIVATE FFmpeg::Shard)
shard_enable_warnings(shard_core_audio)

if(WIN32)
  target_sources(shard_core_audio PRIVATE
    windows/realtime_windows.cpp
    windows/session_scanner.cpp
    windows/wasapi_backend.cpp
    windows/wasapi_stream.cpp
  )
  # audioclientactivationparams.h needs a later NTDDI level than Windows 10 RTM.
  # Process loopback is checked at run time.
  target_compile_definitions(shard_core_audio PRIVATE NTDDI_VERSION=0x0A00000A)
  target_link_libraries(shard_core_audio PRIVATE mmdevapi ole32 avrt user32 uuid ksuser)
else()
  target_sources(shard_core_audio PRIVATE
    linux/audio_graph.cpp
    linux/pipewire_backend.cpp
    linux/pipewire_daemon.cpp
    linux/realtime_linux.cpp
  )
  target_link_libraries(shard_core_audio PRIVATE shard_core_game PkgConfig::SHARD_PIPEWIRE)
endif()

add_subdirectory("${CMAKE_SOURCE_DIR}/core/tests/audio" "${CMAKE_CURRENT_BINARY_DIR}/tests")
