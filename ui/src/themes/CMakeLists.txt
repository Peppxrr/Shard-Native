# shard_ui_themes: finding, translating and applying themes.
find_package(lunasvg CONFIG REQUIRED)
if(WIN32)
  set(_platform windows)
else()
  set(_platform linux)
endif()

# The built-in themes are part of the program, so they are always there.
set(SHARD_BUILTIN_THEMES "")
foreach(id default oled midnight)
  set(_sheet "${CMAKE_SOURCE_DIR}/ui/themes/builtin/${id}/theme.rcss")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_sheet}")
  file(READ "${_sheet}" _rcss)
  string(APPEND SHARD_BUILTIN_THEMES "    {\"${id}\", R\"RCSS(${_rcss})RCSS\"},\n")
endforeach()
configure_file(builtin_themes.h.in "${CMAKE_CURRENT_BINARY_DIR}/include/themes/builtin_themes.h" @ONLY)

add_library(shard_ui_themes STATIC
  css/color.cpp
  css/color.h
  css/declaration.cpp
  css/declaration.h
  css/selector.cpp
  css/selector.h
  css/syntax.cpp
  css/syntax.h
  css/value.cpp
  css/value.h
  file_kind.cpp
  file_kind.h
  layout.cpp
  layout.h
  remote/https_transport.h
  remote/public_address.cpp
  remote/public_address.h
  remote/remote_files.cpp
  remote/remote_files.h
  svg/drawing.cpp
  svg/drawing.h
  svg/svg_scan.cpp
  svg/svg_scan.h
  theme_engine.cpp
  theme_engine.h
  theme_files.cpp
  theme_files.h
  theme_fonts.cpp
  theme_fonts.h
  theme_store.cpp
  theme_store.h
  translator.cpp
  translator.h
  tree_watcher.h
  ${_platform}/https_transport_${_platform}.cpp
  ${_platform}/theme_fonts_${_platform}.cpp
  ${_platform}/tree_watcher_${_platform}.cpp
)
target_include_directories(shard_ui_themes PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/include")
target_link_libraries(shard_ui_themes PUBLIC shard_ui_runtime shard_ui_services shard_shared PRIVATE lunasvg::lunasvg plutovg::plutovg)
if(WIN32)
  target_link_libraries(shard_ui_themes PRIVATE dwrite winhttp ws2_32) # all part of Windows
  target_compile_definitions(shard_ui_themes PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
else()
  find_package(CURL REQUIRED) # the system's, for themes with files from the web
  target_link_libraries(shard_ui_themes PRIVATE CURL::libcurl)
endif()
shard_enable_warnings(shard_ui_themes)

add_subdirectory("${CMAKE_SOURCE_DIR}/ui/tests/themes" "${CMAKE_BINARY_DIR}/ui/tests/themes")
