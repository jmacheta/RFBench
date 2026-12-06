include(GoogleTest)

# the plugin header has no implicit padding, so every appended field changes a structure's size; plugin_layout locks sizes and offsets
add_library(rfbench_test_plugin_header OBJECT plugin_header.c plugin_header.cpp plugin_layout.c plugin_layout.cpp)
target_link_libraries(rfbench_test_plugin_header PRIVATE rfbench_plugin_api)
target_compile_features(rfbench_test_plugin_header PRIVATE cxx_std_26)
target_compile_options(rfbench_test_plugin_header PRIVATE -Wpadded -Werror)

# a module of another plugin ABI version, in C
add_library(rfbench_test_other_abi_plugin MODULE other_abi_plugin.c)
target_link_libraries(rfbench_test_other_abi_plugin PRIVATE rfbench_plugin_api)
rfbench_plugin_exports(rfbench_test_other_abi_plugin)

# the test modules are named so that the plugin search finds them, each set in a directory of its own
set(test_modules_dir ${CMAKE_CURRENT_BINARY_DIR}/modules/$<CONFIG>)
set_target_properties(
  rfbench_test_other_abi_plugin PROPERTIES PREFIX "" SUFFIX .so OUTPUT_NAME rfbench_plugin_other_abi LIBRARY_OUTPUT_DIRECTORY ${test_modules_dir}
)

# a shared library that is no plugin
add_library(rfbench_test_not_a_plugin SHARED not_a_plugin.c)
set_target_properties(
  rfbench_test_not_a_plugin PROPERTIES PREFIX "" SUFFIX .so OUTPUT_NAME rfbench_plugin_not_a_plugin LIBRARY_OUTPUT_DIRECTORY ${test_modules_dir}
)
target_compile_features(rfbench_test_not_a_plugin PRIVATE c_std_23)

add_executable(rfbench_ut_dynamic_plugins ut_dynamic_plugins.cpp)
target_link_libraries(rfbench_ut_dynamic_plugins PRIVATE rfbench_core GTest::gtest_main)
target_compile_definitions(
  rfbench_ut_dynamic_plugins PRIVATE RFBENCH_OTHER_ABI_PLUGIN_PATH="$<TARGET_FILE:rfbench_test_other_abi_plugin>"
                                     RFBENCH_NOT_A_PLUGIN_PATH="$<TARGET_FILE:rfbench_test_not_a_plugin>"
)
add_dependencies(rfbench_ut_dynamic_plugins rfbench_test_other_abi_plugin rfbench_test_not_a_plugin)

add_executable(rfbench_ut_plugin_search ut_plugin_search.cpp)
target_link_libraries(rfbench_ut_plugin_search PRIVATE rfbench_core GTest::gtest_main)
target_compile_definitions(rfbench_ut_plugin_search PRIVATE RFBENCH_SIM_PLUGIN_PATH="$<TARGET_FILE:rfbench_plugin_sim>")
add_dependencies(rfbench_ut_plugin_search rfbench_plugin_sim)
gtest_discover_tests(rfbench_ut_plugin_search)

add_executable(rfbench_ut_builtin_plugins ut_builtin_plugins.cpp)
target_link_libraries(rfbench_ut_builtin_plugins PRIVATE GTest::gtest_main)
rfbench_link_builtin_plugins(rfbench_ut_builtin_plugins sim)

add_executable(rfbench_ut_instrument ut_instrument.cpp)
target_link_libraries(rfbench_ut_instrument PRIVATE GTest::gtest_main)
rfbench_link_builtin_plugins(rfbench_ut_instrument sim)
add_dependencies(rfbench_ut_instrument rfbench_plugin_sim)
gtest_discover_tests(rfbench_ut_instrument)

add_executable(rfbench_ut_iq ut_iq.cpp)
target_link_libraries(rfbench_ut_iq PRIVATE GTest::gtest_main)
rfbench_link_builtin_plugins(rfbench_ut_iq sim)
gtest_discover_tests(rfbench_ut_iq)

add_executable(rfbench_ut_iq_spectrum ut_iq_spectrum.cpp)
target_link_libraries(rfbench_ut_iq_spectrum PRIVATE GTest::gtest_main)
rfbench_link_builtin_plugins(rfbench_ut_iq_spectrum sim)
gtest_discover_tests(rfbench_ut_iq_spectrum)

# the SoapySDR driver's addresses and profiles need neither SoapySDR nor a device
add_executable(rfbench_ut_soapysdr ut_soapysdr.cpp)
target_link_libraries(rfbench_ut_soapysdr PRIVATE rfbench_plugin_api nlohmann_json::nlohmann_json GTest::gtest_main)
target_include_directories(rfbench_ut_soapysdr PRIVATE ${PROJECT_SOURCE_DIR}/plugins/soapysdr)
target_compile_definitions(rfbench_ut_soapysdr PRIVATE RFBENCH_SOAPYSDR_PROFILES="${PROJECT_SOURCE_DIR}/plugins/soapysdr/profiles")
target_compile_features(rfbench_ut_soapysdr PRIVATE cxx_std_26)
gtest_discover_tests(rfbench_ut_soapysdr)

add_executable(rfbench_ut_markers ut_markers.cpp)
target_link_libraries(rfbench_ut_markers PRIVATE rfbench_core GTest::gtest_main)
gtest_discover_tests(rfbench_ut_markers)

add_executable(rfbench_ut_measurements ut_measurements.cpp)
target_link_libraries(rfbench_ut_measurements PRIVATE rfbench_core GTest::gtest_main)
gtest_discover_tests(rfbench_ut_measurements)

add_executable(rfbench_ut_instrument_control ut_instrument_control.cpp)
target_link_libraries(rfbench_ut_instrument_control PRIVATE GTest::gtest_main)
rfbench_link_builtin_plugins(rfbench_ut_instrument_control sim)
gtest_discover_tests(rfbench_ut_instrument_control)

# the fixed safety regressions of plan §2.4, green on every step
add_executable(rfbench_ut_safety ut_safety.cpp)
target_link_libraries(rfbench_ut_safety PRIVATE GTest::gtest_main)
rfbench_link_builtin_plugins(rfbench_ut_safety sim)
gtest_discover_tests(rfbench_ut_safety)

# the frozen server: its tests are configured only with RFBENCH_SERVER=ON
if (RFBENCH_SERVER)
  # the API server through a WebSocket client of Boost.Beast
  add_executable(rfbench_ut_server ut_server.cpp)
  target_link_libraries(rfbench_ut_server PRIVATE rfbench_server Boost::beast GTest::gtest_main)
  target_compile_options(rfbench_ut_server PRIVATE $<$<NOT:$<CONFIG:Debug>>:-Wno-null-dereference>) # see core/server
  rfbench_link_builtin_plugins(rfbench_ut_server sim)
  if (OpenSSL_FOUND)
    target_link_libraries(rfbench_ut_server PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(rfbench_ut_server PRIVATE RFBENCH_TLS)

    # the token store and the certificate
    add_executable(rfbench_ut_security ut_security.cpp)
    target_link_libraries(rfbench_ut_security PRIVATE rfbench_server OpenSSL::Crypto GTest::gtest_main)
    gtest_discover_tests(rfbench_ut_security)
  endif ()
  gtest_discover_tests(rfbench_ut_server PROPERTIES TIMEOUT 60)
endif ()

# the transport library and the tinySA driver are implemented for POSIX only
if (UNIX)
  add_executable(rfbench_ut_transport ut_transport.cpp)
  target_link_libraries(rfbench_ut_transport PRIVATE rfbench_transport GTest::gtest_main)
  gtest_discover_tests(rfbench_ut_transport)

  add_executable(rfbench_ut_tinysa ut_tinysa.cpp)
  target_link_libraries(rfbench_ut_tinysa PRIVATE GTest::gtest_main)
  target_compile_definitions(rfbench_ut_tinysa PRIVATE RFBENCH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
  rfbench_link_builtin_plugins(rfbench_ut_tinysa tinysa)
  gtest_discover_tests(rfbench_ut_tinysa)

  add_executable(rfbench_ut_librevna ut_librevna.cpp)
  target_link_libraries(rfbench_ut_librevna PRIVATE GTest::gtest_main)
  target_compile_definitions(rfbench_ut_librevna PRIVATE RFBENCH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
  rfbench_link_builtin_plugins(rfbench_ut_librevna librevna)
  gtest_discover_tests(rfbench_ut_librevna)

  add_subdirectory(hardware)
endif ()

foreach (target IN ITEMS rfbench_ut_dynamic_plugins rfbench_ut_builtin_plugins)
  target_compile_definitions(${target} PRIVATE RFBENCH_SIM_PLUGIN_PATH="$<TARGET_FILE:rfbench_plugin_sim>")
  add_dependencies(${target} rfbench_plugin_sim)
  gtest_discover_tests(${target})
endforeach ()

# a module exports its entry points and nothing of what it links statically
foreach (plugin IN ITEMS sim tinysa librevna soapysdr)
  if (TARGET rfbench_plugin_${plugin})
    add_test(NAME rfb_plugin_exports_${plugin} COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DMODULE=$<TARGET_FILE:rfbench_plugin_${plugin}> -P
                                                       ${CMAKE_CURRENT_SOURCE_DIR}/expect_only_entry_symbols.cmake
    )
  endif ()
endforeach ()

# rfb finds the sim plugin in the installation's directory of the build tree; the user's own plugins stay out
set(no_user_plugins "XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/no_user_plugins")

# rfb devices lists the plugins with their versions, the refused modules with the reason, and the discovered devices. ([^ ]| )* is any text across
# lines: the CMake regex has no any-character escape and . does not match a newline; drivers may print noise between the refusals and the devices.
set(rfb_devices_regex "sim +0.0.1 [^\n]*rfbench_plugin_sim.so[^\n]*\n(soapysdr [^\n]*\n)?(tinysa [^\n]*\n)?")
string(APPEND rfb_devices_regex "refused: [^\n]*rfbench_plugin_not_a_plugin.so: not an RFBench plugin\n")
string(APPEND rfb_devices_regex "refused: [^\n]*rfbench_plugin_other_abi.so: [^\n]*built for plugin ABI 2[^\n]*")
string(APPEND rfb_devices_regex "([^ ]| )*sim:spectrum\tRFBench\tSimulated spectrum analyzer\t\t")
add_test(NAME rfb_devices COMMAND rfb devices --plugin-path ${test_modules_dir})
set_tests_properties(rfb_devices PROPERTIES ENVIRONMENT "${no_user_plugins}" PASS_REGULAR_EXPRESSION "${rfb_devices_regex}")
add_test(NAME rfb_unknown_option COMMAND ${CMAKE_COMMAND} -DEXPECTED=2 "-DCOMMAND=$<TARGET_FILE:rfb>;--bogus" -P
                                         ${CMAKE_CURRENT_SOURCE_DIR}/expect_exit_code.cmake
)

if (RFBENCH_SERVER)
  # serve listens on IP addresses only
  set(expect_exit ${CMAKE_CURRENT_SOURCE_DIR}/expect_exit_code.cmake)
  add_test(NAME rfb_serve_bad_address COMMAND ${CMAKE_COMMAND} -DEXPECTED=2 "-DCOMMAND=$<TARGET_FILE:rfb>;serve;--listen;nowhere" -P ${expect_exit})
  set_tests_properties(
    rfb_serve_bad_address PROPERTIES ENVIRONMENT
                                     "XDG_RUNTIME_DIR=${CMAKE_CURRENT_BINARY_DIR}/runtime;XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}/config"
  )
endif ()

# the GUI's type check and unit tests in Node.js, and the link to it that rfb serve prints once the GUI is built
if (TARGET rfbench_gui)
  add_test(NAME gui_check COMMAND ${NPM_EXECUTABLE} run --silent check WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/gui)
  add_test(NAME gui_unit COMMAND ${NPM_EXECUTABLE} test --silent WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/gui)
  if (UNIX)
    # a pass expression decides, so the exit status of timeout does not matter
    add_test(NAME rfb_serve_gui_link COMMAND timeout 5 $<TARGET_FILE:rfb> serve --port 0)
    set_tests_properties(
      rfb_serve_gui_link
      PROPERTIES ENVIRONMENT
                 "XDG_RUNTIME_DIR=${CMAKE_CURRENT_BINARY_DIR}/runtime;XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}/config;${no_user_plugins}"
                 PASS_REGULAR_EXPRESSION "rfb serve: the GUI at http://127\\.0\\.0\\.1:[0-9]+/#token=[0-9a-f]+\n"
    )
  endif ()
endif ()
