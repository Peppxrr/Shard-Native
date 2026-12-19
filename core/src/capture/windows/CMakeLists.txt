# Game Capture hook client, its helper tools and the staged payload.
set(SHARD_HOOK_PAYLOAD_SOURCE "${CMAKE_SOURCE_DIR}/vendor/obs-hook-payload/32.2.1")
# What HookSource::create() takes as payloadDir: obs-hook/ next to shardcore.
set(SHARD_HOOK_STAGE_DIR "${CMAKE_BINARY_DIR}/core/obs-hook")
set(_shard_hook_files graphics-hook32.dll graphics-hook64.dll inject-helper32.exe inject-helper64.exe manifest.json)

# The hashes and signers the binary trusts are fixed at build time. The
# manifest staged next to the payload has to agree with them.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SHARD_HOOK_PAYLOAD_SOURCE}/manifest.json")
file(READ "${SHARD_HOOK_PAYLOAD_SOURCE}/manifest.json" SHARD_HOOK_MANIFEST_JSON)
configure_file(hook/hook_payload_pins.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/hook_payload_pins.h" @ONLY)

# The offset helpers are built here, so their hashes are known only at build
# time. Re-signing or patching a staged helper needs a rebuild of the core.
add_subdirectory("${CMAKE_SOURCE_DIR}/core/tools/graphics-offsets" "${CMAKE_BINARY_DIR}/core/tools/graphics-offsets")
set(_offsets_pins "${CMAKE_CURRENT_BINARY_DIR}/generated/hook_offsets_pins.h")
add_custom_command(OUTPUT "${_offsets_pins}"
  COMMAND "${CMAKE_COMMAND}" "-DOUTPUT=${_offsets_pins}" "-DHELPER64=${SHARD_HOOK_OFFSETS64}"
    "-DHELPER32=${SHARD_HOOK_OFFSETS32}" -P "${CMAKE_CURRENT_SOURCE_DIR}/hook/hook_offsets_pins.cmake"
  DEPENDS ${SHARD_HOOK_OFFSETS_TARGETS} "${SHARD_HOOK_OFFSETS64}" ${SHARD_HOOK_OFFSETS32}
    "${CMAKE_CURRENT_SOURCE_DIR}/hook/hook_offsets_pins.cmake"
  VERBATIM)

add_library(shard_core_hook STATIC
  "${_offsets_pins}"
  cursor_capture.cpp
  hook/hook_injector.cpp
  hook/hook_objects.cpp
  hook/hook_offsets.cpp
  hook/hook_payload.cpp
  hook/hook_pipe.cpp
  hook/hook_process.cpp
  hook/hook_source_windows.cpp
  hook/hook_surface.cpp
  hook/hook_window.cpp
  hook/vulkan_layer.cpp
)
shard_enable_warnings(shard_core_hook)
target_include_directories(shard_core_hook PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(shard_core_hook PUBLIC shard_core_base d3d11 dxgi user32 gdi32 advapi32 wintrust crypt32 bcrypt)

# Byte-for-byte copies. The Vulkan manifests are Shard's own; the files in the
# vendor directory are not used because they lack the layer's entry point.
set(_staged "")
foreach(file IN LISTS _shard_hook_files)
  add_custom_command(OUTPUT "${SHARD_HOOK_STAGE_DIR}/${file}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${SHARD_HOOK_PAYLOAD_SOURCE}/${file}" "${SHARD_HOOK_STAGE_DIR}/${file}"
    DEPENDS "${SHARD_HOOK_PAYLOAD_SOURCE}/${file}" VERBATIM)
  list(APPEND _staged "${SHARD_HOOK_STAGE_DIR}/${file}")
endforeach()
foreach(file shard-vulkan32.json shard-vulkan64.json)
  add_custom_command(OUTPUT "${SHARD_HOOK_STAGE_DIR}/${file}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/hook/vulkan/${file}" "${SHARD_HOOK_STAGE_DIR}/${file}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/hook/vulkan/${file}" VERBATIM)
  list(APPEND _staged "${SHARD_HOOK_STAGE_DIR}/${file}")
endforeach()
add_custom_target(shard_hook_payload ALL DEPENDS ${_staged})
add_dependencies(shard_hook_payload ${SHARD_HOOK_OFFSETS_TARGETS})
# Building anything that links the client also stages what it needs at run time.
add_dependencies(shard_core_hook shard_hook_payload)

add_subdirectory("${CMAKE_SOURCE_DIR}/core/tests/hook" "${CMAKE_BINARY_DIR}/core/tests/hook")
