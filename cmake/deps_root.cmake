# Where fetched, git-ignored dependencies live: vendor/ffmpeg, vendor/velopack
# and vcpkg_installed. Normally this checkout. A git worktree has none of them
# and points SHARD_DEPS_ROOT at the main checkout instead (scripts/dev.ps1 and
# dev.sh do this), so dependencies are fetched and built once.
if(NOT DEFINED SHARD_DEPS_ROOT)
  if(DEFINED ENV{SHARD_DEPS_ROOT} AND NOT "$ENV{SHARD_DEPS_ROOT}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{SHARD_DEPS_ROOT}" SHARD_DEPS_ROOT)
  else()
    set(SHARD_DEPS_ROOT "${CMAKE_SOURCE_DIR}")
  endif()
endif()
set(SHARD_DEPS_ROOT "${SHARD_DEPS_ROOT}" CACHE PATH "Checkout holding vendor/ffmpeg and vendor/velopack")
