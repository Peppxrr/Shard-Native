# Starts the real app with a data folder of its own, lets it capture the screen
# for a moment and close by itself. Anything but a clean end fails.
#   cmake -DAPP=<shard> "-DARGS=<more arguments>" -P app_run.cmake
string(RANDOM LENGTH 12 id)
if(WIN32)
  file(TO_CMAKE_PATH "$ENV{TEMP}" temp)
else()
  set(temp /tmp)
endif()
set(folder "${temp}/shard-app-run-${id}")
file(CONFIGURE OUTPUT "${folder}/settings.json" @ONLY CONTENT [=[
{"storage":{"clipsDir":"@folder@/clips"},"capture":{"mode":"screen"},"audio":{"sources":[]},
 "app":{"minimizeToTray":false,"notificationStyle":"none"},"hotkeys":[]}
]=])
execute_process(COMMAND "${APP}" --user-data "${folder}" --no-activate --exit-after 3 ${ARGS}
  RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output TIMEOUT 60)
file(REMOVE_RECURSE "${folder}")
if(NOT result EQUAL 0)
  message(FATAL_ERROR "${APP} ${ARGS} ended with ${result}\n${output}")
endif()
