# FFmpeg 9.0.1 import targets.
#
# Windows: Shard's own pinned build (runtime-dependencies.json ffmpeg.url +
# ffmpeg.sha256) is fetched by scripts/fetch-deps.ps1 into vendor/ffmpeg. The
# archive only contains the shared DLLs, so scripts/ffmpeg/make-dev-package.ps1
# adds include/ from the pinned source release and generates lib/ import
# libraries from the DLLs' own export tables.
#
# Linux: system FFmpeg from RPM Fusion (ffmpeg-devel) is used for now.
set(SHARD_FFMPEG_AVAILABLE OFF)

if(WIN32)
  set(_ffmpeg_root "${SHARD_DEPS_ROOT}/vendor/ffmpeg")
  set(_ffmpeg_include "${_ffmpeg_root}/include")
  set(_ffmpeg_lib "${_ffmpeg_root}/lib")
else()
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(SHARD_SYSTEM_FFMPEG QUIET IMPORTED_TARGET
      libavcodec libavformat libavfilter libavutil libswresample libswscale)
    if(SHARD_SYSTEM_FFMPEG_FOUND)
      set(SHARD_FFMPEG_AVAILABLE ON)
      add_library(FFmpeg::System INTERFACE IMPORTED)
      target_link_libraries(FFmpeg::System INTERFACE PkgConfig::SHARD_SYSTEM_FFMPEG)
    endif()
  endif()
endif()

if(WIN32)
  if(EXISTS "${_ffmpeg_include}/libavcodec/avcodec.h" AND EXISTS "${_ffmpeg_lib}/avcodec.lib")
    set(SHARD_FFMPEG_AVAILABLE ON)
    foreach(_component avcodec avformat avfilter avutil swresample swscale)
      add_library(FFmpeg::${_component} UNKNOWN IMPORTED)
      set_target_properties(FFmpeg::${_component} PROPERTIES
        IMPORTED_LOCATION "${_ffmpeg_lib}/${_component}.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${_ffmpeg_include}")
    endforeach()
  endif()
endif()

if(NOT SHARD_FFMPEG_AVAILABLE)
  message(FATAL_ERROR "FFmpeg 9 development files not found. Windows: run scripts/fetch-deps.ps1. "
    "Linux: install ffmpeg-devel (RPM Fusion). Worktrees: set SHARD_DEPS_ROOT to the main checkout.")
endif()

# One target for both platforms: FFmpeg::Shard.
add_library(shard_ffmpeg INTERFACE)
if(WIN32)
  target_link_libraries(shard_ffmpeg INTERFACE FFmpeg::avcodec FFmpeg::avformat FFmpeg::avfilter FFmpeg::avutil
    FFmpeg::swresample FFmpeg::swscale)
else()
  target_link_libraries(shard_ffmpeg INTERFACE FFmpeg::System)
endif()
add_library(FFmpeg::Shard ALIAS shard_ffmpeg)

# Puts the FFmpeg DLLs next to `target` so it runs from the build tree. Targets
# built into the same directory share one copy step; copying per target races.
function(shard_copy_ffmpeg_runtime target)
  if(NOT WIN32)
    return()
  endif()
  get_target_property(_dir ${target} RUNTIME_OUTPUT_DIRECTORY)
  if(NOT _dir)
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}")
  endif()
  string(MD5 _key "${_dir}")
  string(SUBSTRING "${_key}" 0 8 _key)
  if(NOT TARGET shard_ffmpeg_runtime_${_key})
    file(GLOB _dlls "${SHARD_DEPS_ROOT}/vendor/ffmpeg/bin/*.dll")
    # Nothing links libavdevice and the package leaves it out, so the build tree
    # does without it too: a new dependency on it fails here and not at a user's.
    list(FILTER _dlls EXCLUDE REGEX "/avdevice-[^/]*$")
    set(_copies "")
    foreach(_dll IN LISTS _dlls)
      get_filename_component(_name "${_dll}" NAME)
      add_custom_command(OUTPUT "${_dir}/${_name}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_dll}" "${_dir}/${_name}"
        DEPENDS "${_dll}" VERBATIM)
      list(APPEND _copies "${_dir}/${_name}")
    endforeach()
    add_custom_target(shard_ffmpeg_runtime_${_key} DEPENDS ${_copies})
  endif()
  add_dependencies(${target} shard_ffmpeg_runtime_${_key})
endfunction()
