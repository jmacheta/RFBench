# The server core: the device manager, the protocol and the HTTP/WebSocket server, and the rfb command line. The sources
# are split by concern: the device manager and its clients, the send queue, discovery and the device list, open and
# close, watch and the frame fan-out, the writes and actions, and the answering and logging of requests.
# argparse: the rfb command line; spdlog: the server's logging, the std::format backend keeps the project free of fmt;
# civetweb (cmake/requirements.cmake): the HTTP and WebSocket layer.
project(server LANGUAGES CXX)

CPMAddPackage(NAME argparse GITHUB_REPOSITORY p-ranav/argparse GIT_TAG v3.2 SYSTEM YES)
CPMAddPackage(NAME spdlog GITHUB_REPOSITORY gabime/spdlog GIT_TAG v1.15.3 SYSTEM YES OPTIONS "SPDLOG_USE_STD_FORMAT ON" "SPDLOG_BUILD_SHARED OFF")
add_library(
  rfbench_server STATIC
  src/announcer.cpp
  src/calibration.cpp
  src/calibration_file.cpp
  src/calibration_kits.cpp
  src/calibration_manual.cpp
  src/calibration_sequence.cpp
  src/device_manager.cpp
  src/discovery.cpp
  src/http_server.cpp
  src/iq_streams.cpp
  src/level_calibration.cpp
  src/level_file.cpp
  src/level_sequence.cpp
  src/logging.cpp
  src/measure_files.cpp
  src/measure_header.cpp
  src/measure_memory.cpp
  src/measure_requests.cpp
  src/measure_settings.cpp
  src/open_close.cpp
  src/record.cpp
  src/recorder.cpp
  src/request_log.cpp
  src/send_queue.cpp
  src/spur_sequence.cpp
  src/watch.cpp
  src/write_action.cpp
)
target_include_directories(
  rfbench_server PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_compile_features(rfbench_server PUBLIC cxx_std_26)
target_link_libraries(rfbench_server PUBLIC rfbench_device rfbench_transport PRIVATE rfbench_host rfbench_measure civetweb-c-library spdlog::spdlog)
target_compile_definitions(rfbench_server PRIVATE RFBENCH_VERSION="${RFBench_VERSION}")

add_executable(rfb src/main.cpp)
# Windows: the UTF-8 code page, so that paths and arguments keep their characters
target_sources(rfb PRIVATE "${RFBench_SOURCE_DIR}/cmake/utf8.manifest")
target_link_libraries(rfb PRIVATE rfbench_server argparse::argparse)
target_compile_definitions(rfb PRIVATE RFBENCH_VERSION="${RFBench_VERSION}")
add_dependencies(rfb rfb-plugin-host)

if (RFBENCH_TESTS)
  # The test-only plugin of the event and id tests: it stays in this directory, so `rfb` never loads it and no normal discovery finds it.
  rfbench_add_plugin(evtest SOURCES tests/evtest_plugin.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  add_executable(rfbench_ut_server tests/ut_record.cpp tests/ut_rfb.cpp tests/ut_server.cpp tests/ut_server_calibration.cpp tests/ut_server_level.cpp)
  # The calibration tests compare corrected frames with the simulated device under test, so they link its model.
  target_link_libraries(
    rfbench_ut_server
    PRIVATE rfbench_server
            rfbench_measure
            rfbench_sim
            rfbench_conformance
            rfbench_test_support
            GTest::gtest_main
            civetweb-c-library
  )
  target_include_directories(
    rfbench_ut_server PRIVATE ${CMAKE_SOURCE_DIR}/plugins/sim/src/include_private ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private
                              ${CMAKE_CURRENT_SOURCE_DIR}/src
  )
  # The tests reach the sim plugin the way the server does: a module in a plugin directory, never a linked device. The Rfb suite runs the rfb binary
  # as a child process.
  target_compile_definitions(
    rfbench_ut_server
    PRIVATE RFBENCH_UT_SERVER_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_sim>"
            RFBENCH_UT_EVTEST="$<TARGET_FILE_DIR:rfbench_plugin_evtest>"
            RFBENCH_UT_SERVER_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
            RFBENCH_RFB="$<TARGET_FILE:rfb>"
            RFBENCH_VERSION="${RFBench_VERSION}"
            # The drift check compares the server's method and event names to doc/protocol.md (server/tests/ut_server.cpp).
            RFBENCH_PROJECT_DOC="${CMAKE_CURRENT_SOURCE_DIR}/../doc"
  )
  add_dependencies(rfbench_ut_server rfbench_plugin_sim rfbench_plugin_file rfbench_plugin_evtest rfb)
  gtest_discover_tests(rfbench_ut_server)

  add_executable(rfbench_ut_http tests/ut_http.cpp)
  # The tests speak civetweb's client API, so they include and link civetweb themselves.
  target_link_libraries(rfbench_ut_http PRIVATE rfbench_server rfbench_test_support GTest::gtest_main civetweb-c-library)
  target_compile_definitions(rfbench_ut_http PRIVATE RFBENCH_UT_HTTP_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_sim>")
  add_dependencies(rfbench_ut_http rfbench_plugin_sim)
  gtest_discover_tests(rfbench_ut_http)

  # The protocol fuzz targets send requests to a manager that loads the sim module alone: a fuzzed device.open must never reach a real instrument, so
  # the module is copied to a directory of its own.
  if (UNIX)
    set(fuzz_plugins "${CMAKE_BINARY_DIR}/$<CONFIG>/fuzz_plugins")
    add_custom_target(
      rfbench_fuzz_sim_module COMMAND ${CMAKE_COMMAND} -E make_directory "${fuzz_plugins}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:rfbench_plugin_sim>" "${fuzz_plugins}" DEPENDS rfbench_plugin_sim VERBATIM
    )
    rfbench_add_fuzzer(
      request
      LIBRARY
      rfbench_server
      DEPENDS
      rfbench_fuzz_sim_module
      DEFINITIONS
      "RFBENCH_FUZZ_PLUGINS=\"${fuzz_plugins}\""
    )
    rfbench_add_fuzzer(
      request_method
      LIBRARY
      rfbench_server
      DEPENDS
      rfbench_fuzz_sim_module
      DEFINITIONS
      "RFBENCH_FUZZ_PLUGINS=\"${fuzz_plugins}\""
    )
  endif ()

  # The layer-2 hardware tests: the LibreVNA's thru division through the manager, over the librevna module (the advanced tier skips unless
  # RFBENCH_RF_SETUP names librevna_thru), the LibreVNA's calibration with the LibreCAL (setup librevna_librecal), and the noise-marker comparison
  # over the fsh module (skips unless RFBENCH_RF_SETUP names fsh_input_10db and RFBENCH_FSH_HOST is set), and the level calibration (setup
  # tinysa_lime_<dB>db). All plugin modules share the output directory, so the manager loads every one of them.
  add_executable(rfbench_hw_measure tests/hw_measure.cpp)
  target_link_libraries(rfbench_hw_measure PRIVATE rfbench_server rfbench_measure rfbench_test_support GTest::gtest_main)
  target_compile_definitions(rfbench_hw_measure PRIVATE RFBENCH_HW_MEASURE_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_librevna>")
  add_dependencies(rfbench_hw_measure rfbench_plugin_librevna rfbench_plugin_fsh rfbench_plugin_librecal rfbench_plugin_tinysa)
  if (TARGET rfbench_plugin_soapy)
    add_dependencies(rfbench_hw_measure rfbench_plugin_soapy)
  endif ()
  gtest_discover_tests(rfbench_hw_measure PROPERTIES LABELS hardware_rf TIMEOUT 300)
endif ()
