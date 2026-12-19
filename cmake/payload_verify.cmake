# Official signed OBS Game Capture payload gate.
#
# Ported rule from the old scripts/build.ps1: verify SHA-256 and Authenticode
# signer thumbprints from vendor/obs-hook-payload/<version>/manifest.json.
# Never rebuild, modify or re-sign the payload; a mismatch fails the build.
#
# The gate runs at configure time (and is exposed as the verify_payload target
# for CI).
set(_shard_payload_script_dir "${CMAKE_SOURCE_DIR}/scripts")
if(WIN32)
  find_program(SHARD_POWERSHELL NAMES powershell pwsh)
  if(NOT SHARD_POWERSHELL)
    message(FATAL_ERROR "PowerShell is required to verify the official OBS hook payload (never skip the gate)")
  endif()
  set(_payload_gate_command "${SHARD_POWERSHELL}" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File
      "${_shard_payload_script_dir}/verify-payload.ps1")
else()
  set(_payload_gate_command bash "${_shard_payload_script_dir}/verify-payload.sh")
endif()

execute_process(
  COMMAND ${_payload_gate_command}
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  RESULT_VARIABLE _payload_result
  OUTPUT_VARIABLE _payload_output
  ERROR_VARIABLE _payload_error
)
if(NOT _payload_result EQUAL 0)
  message(FATAL_ERROR "OBS hook payload verification FAILED (never skip):\n${_payload_output}\n${_payload_error}")
endif()
message(STATUS "Verified official signed OBS hook payload (SHA-256 + Authenticode signer)")

add_custom_target(verify_payload
  COMMAND ${_payload_gate_command}
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  USES_TERMINAL
)
