# The decisions of the Linux code: protocols, formats, geometry, graph matching.
# They call no OS, so they are built and run on Windows as well, where most of
# the work on Shard happens.
set(_src "${SHARD_CORE_SRC}")
shard_core_test(shard_linux_logic_tests
  SOURCES
    audio_graph_test.cpp
    desktop_stream_test.cpp
    kwin_windows_test.cpp
    linux_logic_tests.cpp
    vkcapture_protocol_test.cpp
    vulkan_layer_test.cpp
    ${_src}/audio/linux/audio_graph.cpp
    ${_src}/capture/linux/desktop_stream.cpp
    ${_src}/capture/linux/portal_protocol.cpp
    ${_src}/capture/linux/vkcapture_protocol.cpp
    ${_src}/capture/linux/vulkan_layer.cpp
    ${_src}/platform/linux/kwin_windows.cpp
    ${_src}/platform/linux/render_nodes.cpp
    ${_src}/platform/linux/text_file.cpp)
target_include_directories(shard_linux_logic_tests PRIVATE "${CMAKE_SOURCE_DIR}/shared/tests")
shard_enable_warnings(shard_linux_logic_tests)

if(NOT WIN32)
  # Tries GPU, encoders and capture on the real desktop; started by hand
  # (docs/LINUX.md).
  add_executable(shard_linux_probe linux_probe.cpp)
  target_link_libraries(shard_linux_probe PRIVATE shard_core_video shard_core_hook shard_core_replay)
  shard_enable_warnings(shard_linux_probe)
endif()
