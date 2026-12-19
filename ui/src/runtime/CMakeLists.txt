# shard_ui_runtime: window, event loop, RmlUi setup, routing and controls.
find_package(lunasvg CONFIG REQUIRED)

add_library(shard_ui_runtime STATIC
  element_ref.h
  elements/element.cpp
  elements/element.h
  elements/icon.cpp
  elements/icon.h
  elements/image.cpp
  elements/image.h
  files.cpp
  files.h
  fonts.cpp
  fonts.h
  listeners.h
  mapped_file.h
  memory.h
  router.cpp
  router.h
  runtime.cpp
  runtime.h
  scroll_bars.cpp
  scroll_bars.h
  shortcuts.cpp
  shortcuts.h
  size_classes.h
  system.cpp
  system.h
  tasks.cpp
  tasks.h
  view.cpp
  view.h
  ../platform/placement.cpp
  ../platform/placement.h
  ../platform/window.h
)
target_include_directories(shard_ui_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(shard_ui_runtime
  PUBLIC shard_ui_render RmlUi::RmlUi SDL3::SDL3 nlohmann_json::nlohmann_json
  PRIVATE lunasvg::lunasvg Threads::Threads)
shard_enable_warnings(shard_ui_runtime)

target_compile_definitions(shard_ui_runtime PRIVATE _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)

# Development builds load RML, RCSS and images from the source tree, reload them
# with --dev and have RmlUi's debugger. Packaged builds must turn this off, or
# the path of the build machine ends up in the executable.
option(SHARD_UI_USE_SOURCE_ASSETS "Read UI assets from the source tree" ON)
if(SHARD_UI_USE_SOURCE_ASSETS)
  target_compile_definitions(shard_ui_runtime PRIVATE SHARD_UI_SOURCE_ASSETS="${PROJECT_SOURCE_DIR}/ui/assets")
  target_link_libraries(shard_ui_runtime PRIVATE RmlUi::Debugger)
endif()

# The Linux window has nothing but SDL calls in it.
option(SHARD_UI_SDL_WINDOW "Use the Linux window on Windows as well, to try it out there" OFF)

if(WIN32)
  if(SHARD_UI_SDL_WINDOW)
    target_sources(shard_ui_runtime PRIVATE ../platform/linux/window_linux.cpp)
  else()
    target_sources(shard_ui_runtime PRIVATE ../platform/windows/window_windows.cpp)
  endif()
  target_sources(shard_ui_runtime PRIVATE
    windows/memory_windows.cpp
    windows/system_files_windows.cpp)
  target_compile_definitions(shard_ui_runtime PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  target_link_libraries(shard_ui_runtime PRIVATE dwmapi imm32 shcore)
else()
  target_sources(shard_ui_runtime PRIVATE
    ../platform/linux/window_linux.cpp
    linux/memory_linux.cpp
    linux/system_files_linux.cpp)
endif()
