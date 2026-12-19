# shard_ui_services: everything the app does that is not drawing. No SDL and no
# RmlUi, so it can be tested headless. Pages include services/app_services.h.
find_package(ZLIB REQUIRED) # already there for FreeType and libpng

if(WIN32)
  set(_platform ../platform/windows)
  set(_platform_sources
    ${_platform}/audio_output_windows.cpp
    ${_platform}/autostart_windows.cpp
    ${_platform}/child_process_windows.cpp
    ${_platform}/desktop_windows.cpp
    ${_platform}/environment_windows.cpp
    ${_platform}/folder_watcher_windows.cpp
    ${_platform}/keyboard_hook_windows.cpp
    ${_platform}/popup_windows.cpp
    ${_platform}/shell_windows.cpp
    ${_platform}/shortcuts_windows.cpp
    ${_platform}/single_instance_windows.cpp
    ${_platform}/startup_notice_windows.cpp
    ${_platform}/system_info_windows.cpp
    ${_platform}/win_util.cpp
  )
else()
  set(_platform ../platform/linux)
  set(_platform_sources
    ${_platform}/audio_output_linux.cpp
    ${_platform}/autostart_linux.cpp
    ${_platform}/child_process_linux.cpp
    ${_platform}/desktop_linux.cpp
    ${_platform}/environment_linux.cpp
    ${_platform}/folder_watcher_linux.cpp
    ${_platform}/keyboard_hook_linux.cpp
    ${_platform}/popup_linux.cpp
    ${_platform}/shell_linux.cpp
    ${_platform}/shortcuts_linux.cpp
    ${_platform}/single_instance_linux.cpp
    ${_platform}/startup_notice_linux.cpp
    ${_platform}/system_info_linux.cpp
    ${_platform}/tray_linux.cpp
  )
endif()

add_library(shard_ui_services STATIC
  ${_platform_sources}
  capture_model.cpp
  core_client.cpp
  core_messages.cpp
  dev_console.cpp
  diagnostics_bundle.cpp
  diagnostics_service.cpp
  fake_images.cpp
  fake_services.cpp
  hotkey_matcher.cpp
  hotkey_rules.cpp
  hotkey_service.cpp
  icon_service.cpp
  image_file.cpp
  library_query.cpp
  library_service.cpp
  media_access.cpp
  notifier.cpp
  own_files.cpp
  real_services.cpp
  recording_priority.cpp
  session_log.cpp
  settings_service.cpp
  sound_decode.cpp
  sounds.cpp
  storage_service.cpp
  system_service.cpp
  text.cpp
  wire_format.cpp
  worker.cpp
  zip_writer.cpp
)
target_include_directories(shard_ui_services PUBLIC "${CMAKE_SOURCE_DIR}/ui/src")
target_link_libraries(shard_ui_services
  PUBLIC shard_shared shard_media nlohmann_json::nlohmann_json
  PRIVATE FFmpeg::Shard ixwebsocket::ixwebsocket ZLIB::ZLIB Threads::Threads)
target_compile_features(shard_ui_services PUBLIC cxx_std_20)
target_compile_definitions(shard_ui_services PRIVATE SHARD_APP_VERSION="${PROJECT_VERSION}")
get_target_property(_media_type shard_media TYPE)
if(NOT _media_type STREQUAL "INTERFACE_LIBRARY") # else it has headers only
  target_compile_definitions(shard_ui_services PRIVATE SHARD_HAS_MEDIA)
endif()
if(WIN32)
  target_compile_definitions(shard_ui_services PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX UNICODE
    _UNICODE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  target_link_libraries(shard_ui_services PRIVATE advapi32 avrt d2d1 dwmapi dwrite dxgi gdi32 ole32
    shcore shell32 user32)
endif()
if(NOT WIN32)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SHARD_UI_SYSTEMD REQUIRED IMPORTED_TARGET libsystemd) # D-Bus
  target_link_libraries(shard_ui_services PRIVATE PkgConfig::SHARD_UI_SYSTEMD ${CMAKE_DL_LIBS})
endif()
shard_enable_warnings(shard_ui_services)
