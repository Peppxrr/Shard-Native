# shardcore: headless capture/encode/replay service.
#
# One static library per subsystem, each with its own CMakeLists.txt, so
# subsystems and their tests build alone:
#   shard_core_base    log, config, media packets
#   shard_core_game    game registry, detection, sessions, process/window OS code
#   shard_core_video   GPU device, compositor, WGC, encoders (src/gpu)
#   shard_core_hook    Game Capture client + helper tools (src/capture/<os>)
#   shard_core_audio   WASAPI/PipeWire capture, mixer, AAC (src/audio)
#   shard_core_replay  replay ring, recorder, MP4 muxing (src/replay)
# OS code lives in <subsystem>/<os>/ or platform/<os>/; exactly one <os>
# directory is compiled per target.
if(WIN32)
  set(SHARD_PLATFORM windows)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(SHARD_PLATFORM linux)
else()
  message(FATAL_ERROR "Shard Native supports Windows and Linux (Wayland) only")
endif()
set(SHARD_CORE_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(SHARD_PLATFORM_DIR "${SHARD_CORE_SRC}/platform/${SHARD_PLATFORM}")

# Common usage requirements of every core library, tool and test.
add_library(shard_core_options INTERFACE)
target_include_directories(shard_core_options INTERFACE "${SHARD_CORE_SRC}")
target_link_libraries(shard_core_options INTERFACE nlohmann_json::nlohmann_json Threads::Threads)
if(WIN32)
  target_compile_definitions(shard_core_options INTERFACE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  target_compile_options(shard_core_options INTERFACE /utf-8 /Zc:__cplusplus /permissive-)
endif()

add_library(shard_core_base STATIC
  src/log.cpp
  src/config.cpp
  src/media/packet.cpp
)
target_link_libraries(shard_core_base PUBLIC shard_core_options)

add_library(shard_core_game STATIC
  src/game_registry.cpp
  src/launchers.cpp
  src/process_monitor.cpp
  src/detector.cpp
  src/game_session.cpp
  src/system_info.cpp
  src/gpu_engines.cpp
  src/priority_runtime.cpp
  ${SHARD_PLATFORM_DIR}/platform_${SHARD_PLATFORM}.cpp
  ${SHARD_PLATFORM_DIR}/window_system_${SHARD_PLATFORM}.cpp
  ${SHARD_PLATFORM_DIR}/process_monitor_${SHARD_PLATFORM}.cpp
  ${SHARD_PLATFORM_DIR}/launchers_${SHARD_PLATFORM}.cpp
  ${SHARD_PLATFORM_DIR}/gpu_engines_${SHARD_PLATFORM}.cpp
  ${SHARD_PLATFORM_DIR}/priority_task_${SHARD_PLATFORM}.cpp
  ${SHARD_PLATFORM_DIR}/global_shortcuts_${SHARD_PLATFORM}.cpp
)
target_link_libraries(shard_core_game PUBLIC shard_core_base)
target_compile_definitions(shard_core_game PRIVATE SHARD_VERSION="${PROJECT_VERSION}")
if(WIN32)
  target_link_libraries(shard_core_game PUBLIC d3d11 dxgi dwmapi PowrProf uuid ole32 wbemuuid mmdevapi pdh gdi32
    taskschd shell32 oleaut32 advapi32 user32)
else()
  target_sources(shard_core_game PRIVATE
    ${SHARD_PLATFORM_DIR}/kwin_windows.cpp
    ${SHARD_PLATFORM_DIR}/render_nodes.cpp
    ${SHARD_PLATFORM_DIR}/text_file.cpp
  )
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SHARD_WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
  pkg_check_modules(SHARD_SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
  pkg_check_modules(SHARD_EGL REQUIRED IMPORTED_TARGET egl)
  pkg_check_modules(SHARD_PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
  target_link_libraries(shard_core_game PUBLIC PkgConfig::SHARD_WAYLAND PkgConfig::SHARD_SYSTEMD ${CMAKE_DL_LIBS})
endif()

add_subdirectory(src/gpu)
add_subdirectory(src/audio)
add_subdirectory(src/replay)
add_subdirectory(src/capture/${SHARD_PLATFORM})

# ---------------------------------------------------------------------------
# shardcore executable: orchestration, RPC and wiring
# ---------------------------------------------------------------------------
add_executable(shardcore
  src/main.cpp
  src/app.cpp
  src/capture/sources.cpp
  src/encode/encode_hub.cpp
  src/encode/encoders.cpp
  src/perf_monitor.cpp
  src/game_system.cpp
  src/jsonrpc.cpp
  src/server.cpp
)
target_link_libraries(shardcore PRIVATE shard_shared shard_core_game shard_core_video shard_core_hook shard_core_audio
  shard_core_replay ixwebsocket::ixwebsocket)
target_compile_definitions(shardcore PRIVATE SHARD_VERSION="${PROJECT_VERSION}")
if(WIN32)
  set(SHARD_ICON_PATH "${CMAKE_SOURCE_DIR}/ui/assets/app-icons/icon.ico")
  configure_file(src/shardcore.rc.in "${CMAKE_CURRENT_BINARY_DIR}/shardcore.rc" @ONLY)
  target_sources(shardcore PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/shardcore.rc")
  shard_use_utf8_code_page(shardcore)
  # No console window: the app and scripts give the core pipes for stdio,
  # which a GUI-subsystem process inherits normally.
  set_target_properties(shardcore PROPERTIES WIN32_EXECUTABLE ON)
  target_link_options(shardcore PRIVATE /ENTRY:mainCRTStartup)
  shard_copy_ffmpeg_runtime(shardcore)
else()
  set_target_properties(shardcore PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "\$ORIGIN")
endif()

add_subdirectory(tests)
