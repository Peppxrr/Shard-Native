# Version split + shared Windows version-resource helper.
set(SHARD_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(SHARD_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(SHARD_VERSION_PATCH ${PROJECT_VERSION_PATCH})

set(SHARD_VERSION_RC_TEMPLATE "${CMAKE_CURRENT_LIST_DIR}/windows_version.rc.in")

# Makes narrow strings UTF-8 in the process (argv, std::filesystem::path, ANSI
# APIs), as they already are on Linux. Needs Windows 10 1903, which WGC capture
# needs too.
set(SHARD_UTF8_MANIFEST "${CMAKE_CURRENT_LIST_DIR}/utf8.manifest")
function(shard_use_utf8_code_page target)
  if(WIN32)
    target_sources(${target} PRIVATE "${SHARD_UTF8_MANIFEST}")
  endif()
endfunction()

function(shard_add_windows_version_resource target exe_name description icon_path)
  if(NOT WIN32)
    return()
  endif()
  set(_out "${CMAKE_CURRENT_BINARY_DIR}/${target}_version.rc")
  set(SHARD_EXE_NAME "${exe_name}")
  set(SHARD_EXE_DESCRIPTION "${description}")
  set(SHARD_ICON_PATH "${icon_path}")
  configure_file("${SHARD_VERSION_RC_TEMPLATE}" "${_out}" @ONLY)
  target_sources(${target} PRIVATE "${_out}")
  shard_use_utf8_code_page(${target})
endfunction()
