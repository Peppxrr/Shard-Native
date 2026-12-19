# shard_ui_app: the shell and every page except the editor.
file(GLOB_RECURSE sources CONFIGURE_DEPENDS *.cpp *.h)
add_library(shard_ui_app STATIC ${sources})
target_link_libraries(shard_ui_app PUBLIC shard_ui_widgets shard_ui_update)
foreach(part services themes editor)
  if(TARGET shard_ui_${part})
    target_link_libraries(shard_ui_app PUBLIC shard_ui_${part})
  endif()
endforeach()
target_link_libraries(shard_ui_app PRIVATE shard_export_protocol) # Settings asks shard-export for its encoders
shard_enable_warnings(shard_ui_app)

add_subdirectory("${CMAKE_SOURCE_DIR}/ui/tests/app" "${CMAKE_BINARY_DIR}/ui/tests/app")
