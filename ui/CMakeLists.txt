# The app window. Libraries, from the bottom up:
#   shard_ui_render    draws RmlUi (Direct3D 11, OpenGL 3)
#   shard_ui_runtime   window, event loop, RmlUi setup, routing
#   shard_ui_widgets   controls, menus, dialogs, the gallery page
#   shard_ui_services  the app without its pixels
#   shard_ui_themes    theme engine
#   shard_ui_editor    clip editor
#   shard_ui_app       shell and pages; registerApp() from runtime/app_entry.h
# A part without a CMakeLists.txt is skipped, so each can be built before the
# others exist.
find_package(SDL3 CONFIG REQUIRED)
find_package(RmlUi CONFIG REQUIRED)

add_subdirectory(src/render)
add_subdirectory(src/runtime)
add_subdirectory(src/update)
add_subdirectory(src/widgets)
foreach(part services themes editor app)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/${part}/CMakeLists.txt")
    add_subdirectory(src/${part})
  endif()
endforeach()

add_executable(shard WIN32 src/main.cpp)
target_link_libraries(shard PRIVATE shard_ui_widgets shard_ui_update)
if(TARGET shard_ui_app)
  target_link_libraries(shard PRIVATE shard_ui_app)
  target_compile_definitions(shard PRIVATE SHARD_UI_HAS_APP)
endif()
shard_enable_warnings(shard)
shard_copy_ffmpeg_runtime(shard) # the services decode clip sounds and videos
if(WIN32)
  target_compile_definitions(shard PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
    _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)
  target_sources(shard PRIVATE src/platform/windows/shard.manifest)
endif()
shard_copy_ffmpeg_runtime(shard)
shard_add_windows_version_resource(shard "shard" "Shard" "${CMAKE_SOURCE_DIR}/ui/assets/app-icons/icon.ico")

# The pages, styles and icons beside the program. Not a step of linking it: a
# changed page alone must arrive there too, and a deleted one must go.
file(GLOB_RECURSE SHARD_UI_ASSETS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/*")
set(SHARD_UI_ASSETS_STAMP "${CMAKE_CURRENT_BINARY_DIR}/assets.stamp")
add_custom_command(OUTPUT "${SHARD_UI_ASSETS_STAMP}"
  COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_FILE_DIR:shard>/assets"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:shard>/assets"
  COMMAND ${CMAKE_COMMAND} -E touch "${SHARD_UI_ASSETS_STAMP}"
  DEPENDS ${SHARD_UI_ASSETS}
  COMMENT "Copying the pages, styles and icons")
add_custom_target(shard_ui_assets ALL DEPENDS "${SHARD_UI_ASSETS_STAMP}")
add_dependencies(shard shard_ui_assets)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
  add_subdirectory(tests)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/services/CMakeLists.txt")
  add_subdirectory(tests/services)
endif()
if(TARGET shard_ui_app)
  add_subdirectory(tests/pages)
  add_subdirectory(tests/render)
endif()
