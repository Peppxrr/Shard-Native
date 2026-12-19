# The worker's protocol and the client that runs it. Used by the UI; no FFmpeg.
add_library(shard_export_protocol STATIC
  src/export_client.cpp
  src/protocol.cpp
)
target_include_directories(shard_export_protocol PUBLIC include "${CMAKE_SOURCE_DIR}/media/include")
target_link_libraries(shard_export_protocol PUBLIC shard_shared Threads::Threads)
shard_enable_warnings(shard_export_protocol)
if(WIN32)
  target_sources(shard_export_protocol PRIVATE src/windows/child_process_windows.cpp)
  target_compile_definitions(shard_export_protocol PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)
else()
  target_sources(shard_export_protocol PRIVATE src/linux/child_process_linux.cpp)
endif()

# The export itself, apart from main() so the tests can call it.
add_library(shard_export_engine STATIC
  src/audio_track.cpp
  src/encoders.cpp
  src/export_job.cpp
  src/h264_units.cpp
  src/mp4_output.cpp
  src/render.cpp
  src/splice.cpp
)
target_include_directories(shard_export_engine PUBLIC src)
target_link_libraries(shard_export_engine PUBLIC shard_export_protocol shard_media_internal)
shard_enable_warnings(shard_export_engine)
if(WIN32)
  target_sources(shard_export_engine PRIVATE src/windows/gpu_frames_windows.cpp src/windows/platform_windows.cpp)
  target_link_libraries(shard_export_engine PRIVATE d3d11 dxgi)
else()
  target_sources(shard_export_engine PRIVATE src/linux/gpu_frames_linux.cpp src/linux/platform_linux.cpp)
endif()

add_executable(shard-export src/main.cpp)
target_link_libraries(shard-export PRIVATE shard_export_engine)
target_compile_definitions(shard-export PRIVATE SHARD_VERSION="${PROJECT_VERSION}")
shard_enable_warnings(shard-export)
shard_copy_ffmpeg_runtime(shard-export)
shard_add_windows_version_resource(shard-export "shard-export" "Shard Export Worker"
  "${CMAKE_SOURCE_DIR}/ui/assets/app-icons/icon.ico")

add_subdirectory(tests)
