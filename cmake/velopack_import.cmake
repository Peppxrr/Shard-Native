# Velopack C/C++ updater library import target.
#
# Fetched by scripts/fetch-deps.* from the pinned GitHub release asset in
# runtime-dependencies.json (SHA-256 checked) into vendor/velopack (ignored).
set(SHARD_VELOPACK_ROOT "${SHARD_DEPS_ROOT}/vendor/velopack")

if(WIN32)
  set(_velopack_lib "${SHARD_VELOPACK_ROOT}/lib-static/velopack_libc_win_x64_msvc.lib")
else()
  set(_velopack_lib "${SHARD_VELOPACK_ROOT}/lib-static/velopack_libc_linux_x64_gnu.a")
endif()
set(_velopack_include "${SHARD_VELOPACK_ROOT}/include")

if(EXISTS "${_velopack_lib}" AND EXISTS "${_velopack_include}/Velopack.h")
  add_library(Velopack::Velopack STATIC IMPORTED)
  set_target_properties(Velopack::Velopack PROPERTIES
    IMPORTED_LOCATION "${_velopack_lib}"
    INTERFACE_INCLUDE_DIRECTORIES "${_velopack_include}")
  if(WIN32)
    # The library is Rust built for the static C runtime and asks the linker
    # for LIBCMT. Shard uses the DLL runtime everywhere, and a process must not
    # have two; the functions it needs are the same in both.
    set_target_properties(Velopack::Velopack PROPERTIES
      INTERFACE_LINK_LIBRARIES "bcrypt;ntdll;ws2_32;userenv;ole32;shell32;advapi32"
      INTERFACE_LINK_OPTIONS "/NODEFAULTLIB:libcmt")
  endif()
  set(SHARD_VELOPACK_AVAILABLE ON)
  message(STATUS "Velopack import target available")
else()
  set(SHARD_VELOPACK_AVAILABLE OFF)
  message(STATUS "Velopack import target unavailable (run scripts/fetch-deps.ps1 or scripts/fetch-deps.sh)")
endif()
