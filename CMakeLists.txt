cmake_minimum_required(VERSION 3.28)

# VERSION is the single SemVer source for every executable and the Windows
# version resources. It stays above 0.1.x, the versions of the Electron app.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" SHARD_VERSION_RAW)
string(STRIP "${SHARD_VERSION_RAW}" SHARD_VERSION)
if(NOT SHARD_VERSION MATCHES "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$")
  message(FATAL_ERROR "VERSION must be stable major.minor.patch SemVer (got '${SHARD_VERSION}')")
endif()

project(shard-native VERSION ${SHARD_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF) # no C++20 modules; scanning doubles build steps

include(cmake/deps_root.cmake)
include(cmake/version.cmake)
include(cmake/warnings.cmake)
include(cmake/ffmpeg_import.cmake)
include(cmake/velopack_import.cmake)

enable_testing()
find_package(Threads REQUIRED)

# vcpkg manifest dependencies (pinned baseline in vcpkg-configuration.json).
find_package(nlohmann_json CONFIG REQUIRED)
find_package(ixwebsocket CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)

add_subdirectory(shared)
add_subdirectory(media)
add_subdirectory(core)
add_subdirectory(ui)
add_subdirectory(export)

# Official signed OBS hook payload gate (SHA-256 + Authenticode signer
# thumbprints from manifest.json). Never skip; a mismatch fails the build.
include(cmake/payload_verify.cmake)

# Convenience: run every test through CTest after building.
message(STATUS "Shard Native ${PROJECT_VERSION} | platform=${CMAKE_SYSTEM_NAME} | build=${CMAKE_BUILD_TYPE}")
