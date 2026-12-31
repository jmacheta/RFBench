project(server LANGUAGES CXX)

CPMAddPackage(NAME argparse GITHUB_REPOSITORY p-ranav/argparse GIT_TAG 3eda91b2e1ce7d569f84ba295507c4cd8fd96910 VERSION 3.2 SYSTEM YES)
CPMAddPackage(
  NAME spdlog GITHUB_REPOSITORY gabime/spdlog GIT_TAG 6fa36017cfd5731d617e1a934f0e5ea9c4445b13 VERSION 1.15.3 SYSTEM YES
  OPTIONS "SPDLOG_USE_STD_FORMAT ON" "SPDLOG_BUILD_SHARED OFF"
)
add_library(
  rfbench_server STATIC
  src/announcer.cpp
  src/autoset.cpp
  src/calibration.cpp
  src/calibration_file.cpp
  src/calibration_kits.cpp
  src/calibration_manual.cpp
  src/calibration_sequence.cpp
  src/device_events.cpp
  src/device_manager.cpp
  src/discovery.cpp
  src/http_server.cpp
  src/iq_streams.cpp
  src/job_calls.cpp
  src/jobs.cpp
  src/level_calibration.cpp
  src/level_file.cpp
  src/level_sequence.cpp
  src/logging.cpp
  src/measure_files.cpp
  src/measure_header.cpp
  src/measure_memory.cpp
  src/measure_requests.cpp
  src/measure_settings.cpp
  src/monitor.cpp
  src/open_close.cpp
  src/preset.cpp
  src/profiles.cpp
  src/record.cpp
  src/recorder.cpp
  src/request_log.cpp
  src/response_sequence.cpp
  src/run_requests.cpp
  src/run_sequence.cpp
  src/send_queue.cpp
  src/sweep_calls.cpp
  src/tone_calls.cpp
  src/watch.cpp
  src/worker_pool.cpp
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
# the standards' measurement profiles, beside the executable
add_custom_target(
  rfbench_profiles COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/profiles" "${CMAKE_BINARY_DIR}/$<CONFIG>/profiles"
  VERBATIM
)
add_dependencies(rfb rfbench_profiles)

if (RFBENCH_TESTS)
  # it stays in this directory, so that rfb never loads it
  rfbench_add_plugin(evtest SOURCES tests/evtest_plugin.cpp OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  add_executable(
    rfbench_ut_server
    tests/ut_autoset.cpp
    tests/ut_device_events.cpp
    tests/ut_frame_header.cpp
    tests/ut_iq_server.cpp
    tests/ut_jobs.cpp
    tests/ut_measure_files.cpp
    tests/ut_measure_set.cpp
    tests/ut_measurements.cpp
    tests/ut_methods.cpp
    tests/ut_monitor.cpp
    tests/ut_profile_runs.cpp
    tests/ut_profiles.cpp
    tests/ut_protocol.cpp
    tests/ut_record.cpp
    tests/ut_requests.cpp
    tests/ut_rfb.cpp
    tests/ut_run.cpp
    tests/ut_send_queue.cpp
    tests/ut_server.cpp
    tests/ut_server_calibration.cpp
    tests/ut_server_level.cpp
  )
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
  target_compile_definitions(
    rfbench_ut_server
    PRIVATE RFBENCH_UT_SERVER_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_sim>"
            RFBENCH_UT_EVTEST="$<TARGET_FILE_DIR:rfbench_plugin_evtest>"
            RFBENCH_UT_SERVER_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
            RFBENCH_RFB="$<TARGET_FILE:rfb>"
            RFBENCH_VERSION="${RFBench_VERSION}"
            RFBENCH_PROJECT_DOC="${CMAKE_CURRENT_SOURCE_DIR}/../doc"
            RFBENCH_UT_SERVER_PROFILES="${CMAKE_CURRENT_SOURCE_DIR}/profiles"
  )
  add_dependencies(rfbench_ut_server rfbench_plugin_sim rfbench_plugin_file rfbench_plugin_evtest rfb)
  gtest_discover_tests(rfbench_ut_server)

  add_executable(rfbench_ut_http tests/ut_http.cpp)
  target_link_libraries(rfbench_ut_http PRIVATE rfbench_server rfbench_test_support GTest::gtest_main civetweb-c-library)
  target_compile_definitions(
    rfbench_ut_http PRIVATE RFBENCH_UT_HTTP_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_sim>"
                            RFBENCH_UT_EVTEST="$<TARGET_FILE_DIR:rfbench_plugin_evtest>"
  )
  add_dependencies(rfbench_ut_http rfbench_plugin_sim rfbench_plugin_evtest)
  gtest_discover_tests(rfbench_ut_http)

  # a fuzzed device.open must never reach an instrument: the sim module alone, in a directory of its own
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
    rfbench_add_fuzzer(
      session
      LIBRARY
      rfbench_server
      DEPENDS
      rfbench_fuzz_sim_module
      DEFINITIONS
      "RFBENCH_FUZZ_PLUGINS=\"${fuzz_plugins}\""
    )
  endif ()

  # setups: librevna_thru, librevna_librecal, tinysa_lime_<dB>db, fsh_input_10db with RFBENCH_FSH_HOST
  add_executable(rfbench_hw_measure tests/hw_measure.cpp)
  target_link_libraries(rfbench_hw_measure PRIVATE rfbench_server rfbench_measure rfbench_test_support GTest::gtest_main)
  target_compile_definitions(rfbench_hw_measure PRIVATE RFBENCH_HW_MEASURE_PLUGINS="$<TARGET_FILE_DIR:rfbench_plugin_librevna>")
  add_dependencies(rfbench_hw_measure rfbench_plugin_librevna rfbench_plugin_fsh rfbench_plugin_librecal rfbench_plugin_tinysa)
  if (TARGET rfbench_plugin_soapy)
    add_dependencies(rfbench_hw_measure rfbench_plugin_soapy)
  endif ()
  gtest_discover_tests(rfbench_hw_measure PROPERTIES LABELS hardware_rf TIMEOUT 300)
endif ()
