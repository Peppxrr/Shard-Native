# shard_media: demux, decode, playback, thumbnails and waveforms, shared by the
# UI and shard-export. OS code lives in src/{windows,linux}; exactly one of
# them is compiled.
add_library(shard_media STATIC
  src/audio_mixer.cpp
  src/ff.cpp
  src/pixels.cpp
  src/playback_audio.cpp
  src/player.cpp
  src/previews.cpp
  src/probe.cpp
  src/timeline.cpp
  src/video_feed.cpp
  src/video_reader.cpp
  src/waveform.cpp
)
target_include_directories(shard_media PUBLIC include PRIVATE src)
target_link_libraries(shard_media PUBLIC Threads::Threads PRIVATE FFmpeg::Shard)
shard_enable_warnings(shard_media)
if(WIN32)
  target_sources(shard_media PRIVATE
    src/windows/audio_output_wasapi.cpp
    src/windows/hw_device_windows.cpp
    src/windows/wait_timer_windows.cpp
  )
  target_compile_definitions(shard_media PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  target_link_libraries(shard_media PRIVATE avrt d3d11 dxgi ole32)
else()
  target_sources(shard_media PRIVATE
    src/linux/audio_output_pipewire.cpp
    src/linux/hw_device_linux.cpp
    src/linux/wait_timer_linux.cpp
  )
  # Without PipeWire the player runs on the system clock, silently.
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(PIPEWIRE QUIET IMPORTED_TARGET libpipewire-0.3)
  endif()
  if(TARGET PkgConfig::PIPEWIRE)
    target_link_libraries(shard_media PRIVATE PkgConfig::PIPEWIRE)
    target_compile_definitions(shard_media PRIVATE SHARD_HAS_PIPEWIRE)
  else()
    message(STATUS "libpipewire-0.3 not found: playback has no sound")
  endif()
endif()

# The readers, mixer and FFmpeg wrappers behind the public API, for shard-export
# and the tests.
add_library(shard_media_internal INTERFACE)
target_include_directories(shard_media_internal INTERFACE src)
target_link_libraries(shard_media_internal INTERFACE shard_media FFmpeg::Shard)
if(WIN32)
  target_compile_definitions(shard_media_internal INTERFACE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)
endif()

add_subdirectory(tests)
