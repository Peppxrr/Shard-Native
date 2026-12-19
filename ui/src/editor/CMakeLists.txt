# shard_ui_editor_model: the editing rules and all timeline maths. No RmlUi and
# no SDL, so it can be tested without a window.
add_library(shard_ui_editor_model STATIC
  model.cpp model.h
  timeline_control.cpp timeline_control.h
  timeline_picture.cpp timeline_picture.h
  timeline_scale.cpp timeline_scale.h
)
target_include_directories(shard_ui_editor_model PUBLIC "${CMAKE_SOURCE_DIR}/ui/src")
target_link_libraries(shard_ui_editor_model PUBLIC shard_shared shard_media nlohmann_json::nlohmann_json)
shard_enable_warnings(shard_ui_editor_model)

# shard_ui_editor: the editor page, its elements and its media. The page uses
# the app's services and remembered state, and the app registers the page, so
# the two libraries need each other; CMake links such static libraries twice.
add_library(shard_ui_editor STATIC
  clip_export.cpp clip_export.h
  clip_media.cpp clip_media.h
  controls.cpp controls.h
  editor_media.cpp editor_media.h
  editor_page.cpp
  export_result.cpp export_result.h
  sample_media.cpp
  timeline_element.cpp timeline_element.h
)
target_link_libraries(shard_ui_editor
  PUBLIC shard_ui_editor_model shard_ui_runtime shard_ui_widgets shard_ui_services shard_ui_app shard_media shard_export_protocol)
shard_enable_warnings(shard_ui_editor)

add_subdirectory("${CMAKE_SOURCE_DIR}/ui/tests/editor" "${CMAKE_BINARY_DIR}/ui/tests/editor")
