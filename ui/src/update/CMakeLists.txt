# In-app updates on the Velopack library: state machine, schedule, storage and
# the transport of each platform. It has no window; see update_service.h for
# what the application shell has to provide.
if(NOT SHARD_VELOPACK_AVAILABLE)
  message(FATAL_ERROR "The Velopack library is missing. Run scripts/fetch-deps.ps1 or scripts/fetch-deps.sh. "
    "Worktrees: set SHARD_DEPS_ROOT to the main checkout.")
endif()

if(WIN32)
  set(_platform_sources
    platform/windows/http_client.cpp
    platform/windows/install_location_windows.cpp
    platform/windows/installer_hooks_windows.cpp
    platform/windows/login_items.cpp
    platform/windows/migration_windows.cpp
    platform/windows/run_program.cpp
    platform/windows/update_source_windows.cpp)
else()
  set(_platform_sources
    platform/linux/install_location_linux.cpp
    platform/linux/installer_hooks_linux.cpp
    platform/linux/migration_linux.cpp
    platform/linux/update_source_linux.cpp)
endif()

add_library(shard_ui_update STATIC
  electron_migration.cpp
  installer_hooks.cpp
  sha256.cpp
  update_controller.cpp
  update_feed.cpp
  update_log.cpp
  update_service.cpp
  update_storage.cpp
  update_view.cpp
  velopack_backend.cpp
  version.cpp
  ${_platform_sources})
target_include_directories(shard_ui_update PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(shard_ui_update PUBLIC shard_shared PRIVATE Velopack::Velopack)
shard_enable_warnings(shard_ui_update)
if(WIN32)
  target_compile_definitions(shard_ui_update PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_link_libraries(shard_ui_update PRIVATE winhttp advapi32 shell32 ole32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(shard_ui_update PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

add_subdirectory(tests)
