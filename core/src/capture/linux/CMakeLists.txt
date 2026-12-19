# Game capture through obs-vkcapture: Shard's side of it, and the libraries
# that games load.
add_library(shard_core_hook STATIC
  vkcapture_protocol.cpp
  vkcapture_server.cpp
  vkcapture_source.cpp
)
target_link_libraries(shard_core_hook PUBLIC shard_core_video)
shard_enable_warnings(shard_core_hook)

# The libraries are obs-vkcapture as it is (GPL-2.0-or-later), staged next to
# shardcore. Without them Shard still captures games on systems that have the
# obs-vkcapture package.
option(SHARD_BUILD_VKCAPTURE_LAYER "Build the obs-vkcapture libraries for Vulkan and OpenGL games" ON)
if(SHARD_BUILD_VKCAPTURE_LAYER)
  find_package(Vulkan QUIET)
  find_package(OpenGL QUIET)
  if(NOT Vulkan_FOUND OR NOT OpenGL_FOUND)
    message(WARNING "Vulkan or OpenGL development files are missing: Shard is built without the obs-vkcapture "
      "libraries, and Linux games are captured from the desktop.")
    set(SHARD_BUILD_VKCAPTURE_LAYER OFF)
  endif()
endif()
if(SHARD_BUILD_VKCAPTURE_LAYER)
  include(FetchContent)
  set(BUILD_PLUGIN OFF CACHE BOOL "The OBS plugin of obs-vkcapture, which Shard does not need" FORCE)
  # v1.5.6
  FetchContent_Declare(obs_vkcapture
    GIT_REPOSITORY https://github.com/nowrep/obs-vkcapture.git
    GIT_TAG a9ea91fe1994708067e95d4159852b11b4209a16
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(obs_vkcapture)
  set(_stage "${CMAKE_BINARY_DIR}/core/vkcapture")
  add_custom_target(shard_vkcapture_layer ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_stage}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:VkLayer_obs_vkcapture> $<TARGET_FILE:obs_glcapture>
      "${_stage}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${obs_vkcapture_SOURCE_DIR}/LICENSE" "${_stage}/LICENSE"
    DEPENDS VkLayer_obs_vkcapture obs_glcapture
    VERBATIM)
endif()
