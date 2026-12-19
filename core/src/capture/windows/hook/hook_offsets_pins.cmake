# Writes the header with the SHA-256 of the offset helpers just built.
#   cmake -DOUTPUT=<header> -DHELPER64=<exe> [-DHELPER32=<exe>] -P hook_offsets_pins.cmake
set(sha64 "")
set(sha32 "")
file(SHA256 "${HELPER64}" sha64)
if(HELPER32)
  file(SHA256 "${HELPER32}" sha32)
endif()
file(WRITE "${OUTPUT}" "// Generated from the built get-graphics-offsets programs.
#pragma once

namespace shard::hook {
inline constexpr char kOffsetsHelper64Sha256[] = \"${sha64}\";
inline constexpr char kOffsetsHelper32Sha256[] = \"${sha32}\"; // empty: not built
}
")
