# GPU device, compositor, desktop/window capture and video encoders.
set(_src "${SHARD_CORE_SRC}")

add_library(shard_core_video STATIC
  ${_src}/compositor/scene.cpp
  ${_src}/compositor/video_pipeline.cpp
  ${_src}/encode/encoder_catalog.cpp
  ${_src}/encode/video_encoder.cpp
)
target_link_libraries(shard_core_video PUBLIC shard_core_base shard_core_game PRIVATE FFmpeg::Shard)

if(WIN32)
  # Shaders are compiled at build time, so the core never loads the compiler.
  find_program(SHARD_FXC fxc REQUIRED)
  set(_hlsl "${_src}/compositor/windows/compose.hlsl")
  set(_shaders "${CMAKE_CURRENT_BINARY_DIR}/generated/shaders")
  foreach(_entry vsQuad psColor psCursor psLuma psChroma)
    string(SUBSTRING ${_entry} 0 2 _stage)
    add_custom_command(OUTPUT "${_shaders}/${_entry}.h"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${_shaders}"
      COMMAND "${SHARD_FXC}" /nologo /T ${_stage}_5_0 /E ${_entry} /O3 /WX /Fh "${_shaders}/${_entry}.h" "${_hlsl}"
      DEPENDS "${_hlsl}" VERBATIM)
    list(APPEND _headers "${_shaders}/${_entry}.h")
  endforeach()
  target_sources(shard_core_video PRIVATE ${_headers}
    windows/d3d11_device.cpp
    ${_src}/compositor/windows/compositor_d3d11.cpp
    ${_src}/compositor/windows/frame_pacer_windows.cpp
    ${_src}/encode/windows/surface_input_windows.cpp
    ${_src}/capture/windows/wgc_source.cpp
    ${_src}/capture/windows/capture_targets_windows.cpp
  )
  target_include_directories(shard_core_video PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
  target_link_libraries(shard_core_video PUBLIC d3d11 dxgi dxguid avrt runtimeobject dwmapi PowrProf PRIVATE gdi32)
else()
  target_sources(shard_core_video PRIVATE
    linux/egl_device.cpp
    linux/gl_functions.cpp
    ${_src}/compositor/linux/compositor_gl.cpp
    ${_src}/compositor/linux/frame_pacer_linux.cpp
    ${_src}/encode/linux/surface_input_linux.cpp
    ${_src}/capture/linux/capture_targets_linux.cpp
    ${_src}/capture/linux/desktop_feed.cpp
    ${_src}/capture/linux/desktop_stream.cpp
    ${_src}/capture/linux/picture_copy.cpp
    ${_src}/capture/linux/portal_protocol.cpp
    ${_src}/capture/linux/portal_source.cpp
    ${_src}/capture/linux/screencast_portal.cpp
    ${_src}/capture/linux/video_stream.cpp
    ${_src}/capture/linux/vulkan_layer.cpp
  )
  target_link_libraries(shard_core_video PUBLIC PkgConfig::SHARD_EGL PRIVATE PkgConfig::SHARD_PIPEWIRE)
endif()
