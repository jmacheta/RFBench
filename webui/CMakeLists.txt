# The web UI: a Vite + Svelte 5 project that npm builds into ${CMAKE_BINARY_DIR}/$<CONFIG>/webui, the placeholder page
# when Node.js is not available, and Vitest and Playwright as CTest tests. A CMake project like every component; it
# compiles no C++, and its tests keep the npm layout (Vitest in src/lib/, Playwright in e2e/) because the npm scripts
# and their configs name those paths.
project(rfbench_webui NONE)

option(RFBENCH_WEBUI "Build the web UI with Node.js" ON)

set(RFBENCH_WEBUI_OUT "${CMAKE_BINARY_DIR}/$<CONFIG>/webui")

set(webui_node_ok OFF)
if (RFBENCH_WEBUI)
  # Windows: npm.cmd first; the plain npm beside it is a shell script, which does not start there
  find_program(npm NAMES npm.cmd npm)
  if (npm)
    execute_process(
      COMMAND node --version OUTPUT_VARIABLE webui_node_version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE webui_node_result
      TIMEOUT 30
    )
    if (webui_node_result EQUAL 0 AND webui_node_version MATCHES "^v([0-9]+)")
      if (CMAKE_MATCH_1 GREATER_EQUAL 22)
        set(webui_node_ok ON)
      endif ()
    endif ()
  endif ()
endif ()

if (RFBENCH_WEBUI AND npm AND webui_node_ok)
  add_custom_target(
    rfbench_webui ALL COMMAND ${CMAKE_COMMAND} "-DNPM=${npm}" -P "${CMAKE_CURRENT_SOURCE_DIR}/npm_install.cmake"
    COMMAND ${CMAKE_COMMAND} -E env "RFBENCH_WEBUI_OUT_DIR=${RFBENCH_WEBUI_OUT}" "${npm}" run build WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    VERBATIM
  )
else ()
  if (RFBENCH_WEBUI)
    message(WARNING "webui: npm was not found or Node.js is older than 22; only the placeholder page is built")
  endif ()
  add_custom_target(
    rfbench_webui ALL COMMAND ${CMAKE_COMMAND} -E make_directory "${RFBENCH_WEBUI_OUT}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/placeholder/index.html" "${RFBENCH_WEBUI_OUT}/index.html"
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} VERBATIM
  )
endif ()

if (RFBENCH_TESTS AND RFBENCH_WEBUI AND npm AND webui_node_ok)
  add_test(NAME rfbench_webui_unit COMMAND "${npm}" run test)
  set_tests_properties(
    rfbench_webui_unit PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} LABELS "webui" ENVIRONMENT "RFBENCH_RFB=$<TARGET_FILE:rfb>"
  )

  # The end-to-end tests only when the Playwright CLI answers; its Chromium is installed by hand.
  execute_process(
    COMMAND ${CMAKE_COMMAND} -E env npm_config_yes=true npx playwright --version WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    RESULT_VARIABLE webui_playwright_result OUTPUT_QUIET ERROR_QUIET TIMEOUT 120
  )
  # a cross build's rfb does not run here
  if (webui_playwright_result EQUAL 0 AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME rfbench_webui_e2e COMMAND "${npm}" run test:e2e)
    set_tests_properties(
      rfbench_webui_e2e PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} LABELS "webui_e2e" ENVIRONMENT
                                   "RFBENCH_RFB=$<TARGET_FILE:rfb>;RFBENCH_WEBUI_DIR=${RFBENCH_WEBUI_OUT}"
    )
    # every browser wait is 10 s at most, so it does not share the cores with the other tests
    set_tests_properties(rfbench_webui_e2e PROPERTIES RUN_SERIAL TRUE)
  endif ()
endif ()
