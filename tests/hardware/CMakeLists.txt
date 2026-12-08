# Tests on the attached instruments: they run only with RFBENCH_HARDWARE=1 and are labelled hardware, so that `ctest -L hardware` selects them and
# `ctest -LE hardware` leaves them out; the longest runs carry hw_long instead
add_executable(rfbench_hw_tinysa tinysa.cpp)
target_link_libraries(rfbench_hw_tinysa PRIVATE rfbench_analysis rfbench_transport fmt::fmt GTest::gtest_main)
target_include_directories(rfbench_hw_tinysa PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(rfbench_hw_tinysa PRIVATE RFBENCH_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")
rfbench_link_builtin_plugins(rfbench_hw_tinysa tinysa)
gtest_discover_tests(rfbench_hw_tinysa PROPERTIES LABELS hardware TIMEOUT 300)

# the SoapySDR driver's module, with its profiles next to it
if (TARGET rfbench_plugin_soapysdr)
  add_executable(rfbench_hw_soapysdr soapysdr.cpp)
  target_link_libraries(rfbench_hw_soapysdr PRIVATE rfbench_acquisition rfbench_analysis fmt::fmt GTest::gtest_main)
  target_compile_definitions(rfbench_hw_soapysdr PRIVATE RFBENCH_SOAPYSDR_PLUGIN_PATH="$<TARGET_FILE:rfbench_plugin_soapysdr>")
  add_dependencies(rfbench_hw_soapysdr rfbench_plugin_soapysdr)
  # the scan from 70 MHz to 6 GHz takes about 9 minutes: it is labelled hw_long only (a label that contains "hardware" would match `ctest -L
  # hardware`, a regular expression)
  gtest_discover_tests(rfbench_hw_soapysdr TEST_FILTER -SoapyHardware.ScansFrom70MHzTo6GHz PROPERTIES LABELS hardware TIMEOUT 900)
  gtest_discover_tests(rfbench_hw_soapysdr TEST_FILTER SoapyHardware.ScansFrom70MHzTo6GHz PROPERTIES LABELS hw_long TIMEOUT 1800)
endif ()

# the LibreVNA driver's module with LibreVNA-GUI, and the LibreSDR and the tinySA that look at its generator
if (TARGET rfbench_plugin_soapysdr)
  add_executable(rfbench_hw_librevna librevna.cpp)
  target_link_libraries(rfbench_hw_librevna PRIVATE rfbench_acquisition fmt::fmt GTest::gtest_main)
  target_compile_definitions(
    rfbench_hw_librevna
    PRIVATE RFBENCH_LIBREVNA_PLUGIN_PATH="$<TARGET_FILE:rfbench_plugin_librevna>"
            RFBENCH_SOAPYSDR_PLUGIN_PATH="$<TARGET_FILE:rfbench_plugin_soapysdr>" RFBENCH_TINYSA_PLUGIN_PATH="$<TARGET_FILE:rfbench_plugin_tinysa>"
            RFBENCH_HARDWARE_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  )
  add_dependencies(rfbench_hw_librevna rfbench_plugin_librevna rfbench_plugin_soapysdr rfbench_plugin_tinysa)
  gtest_discover_tests(rfbench_hw_librevna PROPERTIES LABELS hardware TIMEOUT 300)
endif ()

# the RSA driver, built in: only the RSA507A is discovered and opened; the tracking generator and the GNSS antenna power stay off
if (TARGET rfbench_plugin_rsa_builtin)
  add_executable(rfbench_hw_rsa rsa.cpp)
  target_link_libraries(rfbench_hw_rsa PRIVATE rfbench_acquisition rfbench_analysis fmt::fmt GTest::gtest_main)
  rfbench_link_builtin_plugins(rfbench_hw_rsa rsa)
  gtest_discover_tests(rfbench_hw_rsa PROPERTIES LABELS hardware TIMEOUT 300)
endif ()

# the FSH driver, built in: the FSH discovered on USB, and the one at RFBENCH_FSH_HOST on the LAN
if (TARGET rfbench_plugin_fsh_builtin)
  add_executable(rfbench_hw_fsh fsh.cpp)
  target_link_libraries(rfbench_hw_fsh PRIVATE rfbench_acquisition rfbench_transport fmt::fmt GTest::gtest_main)
  rfbench_link_builtin_plugins(rfbench_hw_fsh fsh)
  gtest_discover_tests(rfbench_hw_fsh PROPERTIES LABELS hardware TIMEOUT 300)
endif ()
