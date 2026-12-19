# shard_ui_render: draws RmlUi. Direct3D 11 on Windows, OpenGL 3.3 on Linux. The
# latter can be asked for on Windows as well (RuntimeOptions::opengl), which is
# how it is compared with the former.
add_library(shard_ui_render STATIC
  effects.cpp
  effects.h
  gl3/egl.cpp
  gl3/egl.h
  gl3/gl_backend.cpp
  gl3/gl_backend.h
  gl3/gl_functions.cpp
  gl3/gl_functions.h
  gl3/gl_renderer.cpp
  gl3/gl_renderer.h
  gl3/gl_shaders.h
  gpu_backend.cpp
  gpu_backend.h
  image_decode.cpp
  image_decode.h
  mesh_aa.cpp
  mesh_aa.h
  recorder.cpp
  recorder.h
  renderer.h
  video_surface.h
)
target_include_directories(shard_ui_render PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(shard_ui_render
  PUBLIC RmlUi::RmlUi shard_media
  PRIVATE SDL3::SDL3 FFmpeg::Shard)
shard_enable_warnings(shard_ui_render)

if(WIN32)
  target_sources(shard_ui_render PRIVATE
    windows/d3d11_backend.cpp
    windows/d3d11_backend.h
    windows/d3d11_renderer.cpp
    windows/shaders/ui.hlsl
  )
  set_source_files_properties(windows/shaders/ui.hlsl PROPERTIES VS_TOOL_OVERRIDE "None" HEADER_FILE_ONLY TRUE)
  target_compile_definitions(shard_ui_render PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(shard_ui_render PRIVATE d3d11 dxgi dxguid)

  # Shaders are compiled at build time: no d3dcompiler DLL to ship, no compile
  # at startup and shader errors are build errors.
  find_program(SHARD_FXC fxc HINTS "$ENV{WindowsSdkVerBinPath}/x64"
    "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64" REQUIRED)
  set(shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
  file(MAKE_DIRECTORY "${shader_dir}")
  set(shader_source "${CMAKE_CURRENT_SOURCE_DIR}/windows/shaders/ui.hlsl")
  set(shader_headers "")
  foreach(entry VS_Main VS_Blit PS_Colour PS_Texture PS_MaskDraw PS_MaskIntersect PS_Gradient PS_Copy PS_Replace
      PS_ColourMatrix PS_BlendMask PS_Shadow PS_Halve PS_Blur PS_Scale PS_VideoYuv PS_VideoRgb)
    string(SUBSTRING ${entry} 0 2 stage)
    string(TOLOWER ${stage} stage)
    set(header "${shader_dir}/${entry}.h")
    add_custom_command(OUTPUT "${header}"
      COMMAND "${SHARD_FXC}" /nologo /WX /O3 /T ${stage}_5_0 /E ${entry} /Vn k${entry} /Fh "${header}" "${shader_source}"
      DEPENDS "${shader_source}" COMMENT "Compiling shader ${entry}" VERBATIM)
    list(APPEND shader_headers "${header}")
  endforeach()
  target_sources(shard_ui_render PRIVATE ${shader_headers})
  target_include_directories(shard_ui_render PRIVATE "${shader_dir}")
else()
  target_sources(shard_ui_render PRIVATE linux/renderer_linux.cpp)
endif()
