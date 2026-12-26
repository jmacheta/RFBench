project(librevna LANGUAGES CXX)

# libusb-1.0 is the system's on Linux; Windows has none, so CPM builds it from source
if (WIN32)
  CPMAddPackage(
    NAME libusb-cmake GITHUB_REPOSITORY libusb/libusb-cmake GIT_TAG v1.0.29-0 SYSTEM YES OPTIONS "LIBUSB_BUILD_SHARED_LIBS OFF"
                                                                                                 "LIBUSB_INSTALL_TARGETS OFF"
  )
  set(libusb_target usb-1.0)
  install(FILES "${libusb-cmake_SOURCE_DIR}/libusb/COPYING" DESTINATION licenses COMPONENT rfbench RENAME libusb.txt)
  # the sources name the header as Linux installs it
  configure_file("${libusb-cmake_SOURCE_DIR}/libusb/libusb/libusb.h" "${CMAKE_CURRENT_BINARY_DIR}/include/libusb-1.0/libusb.h" COPYONLY)
  target_include_directories(usb-1.0 SYSTEM INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>)
else ()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
  set(libusb_target PkgConfig::LIBUSB)
endif ()

add_library(
  rfbench_librevna STATIC
  src/acquire.cpp
  src/address.cpp
  src/compute.cpp
  src/driver.cpp
  src/librevna_device.cpp
  src/link.cpp
  src/packet.cpp
  src/read_write.cpp
  src/schema.cpp
  src/settings.cpp
  src/window.cpp
)
target_include_directories(
  rfbench_librevna PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include>
  PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/include_private>
)
target_link_libraries(rfbench_librevna PUBLIC rfbench_device rfbench_transport PRIVATE ${libusb_target})
set_target_properties(rfbench_librevna PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

if (UNIX)
  rfbench_add_fuzzer(librevna_packet LIBRARY rfbench_librevna)
  rfbench_add_fuzzer(librevna_locator LIBRARY rfbench_librevna)
endif ()

rfbench_add_plugin(librevna SOURCES src/plugin.cpp)
target_link_libraries(rfbench_plugin_librevna PRIVATE rfbench_librevna)

if (RFBENCH_TESTS)
  add_executable(
    rfbench_ut_librevna tests/ut_acquire.cpp tests/ut_compute.cpp tests/ut_open.cpp tests/ut_pure.cpp tests/ut_replay.cpp tests/ut_write.cpp
  )
  target_include_directories(rfbench_ut_librevna PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  target_link_libraries(rfbench_ut_librevna PRIVATE rfbench_librevna ${libusb_target} GTest::gtest_main)
  target_compile_definitions(
    rfbench_ut_librevna PRIVATE RFBENCH_UT_LIBREVNA_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                                RFBENCH_UT_MODULE_LIBREVNA="$<TARGET_FILE:rfbench_plugin_librevna>"
  )
  gtest_discover_tests(rfbench_ut_librevna)

  add_executable(rfbench_conformance_librevna tests/conformance.cpp)
  target_include_directories(rfbench_conformance_librevna PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  target_link_libraries(rfbench_conformance_librevna PRIVATE rfbench_librevna rfbench_conformance GTest::gtest_main)
  target_compile_definitions(rfbench_conformance_librevna PRIVATE RFBENCH_UT_MODULE_LIBREVNA="$<TARGET_FILE:rfbench_plugin_librevna>")
  add_dependencies(rfbench_conformance_librevna rfbench_plugin_librevna)
  gtest_discover_tests(rfbench_conformance_librevna PROPERTIES LABELS conformance)

  add_executable(rfbench_hw_librevna tests/hw_librevna.cpp)
  target_include_directories(rfbench_hw_librevna PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/include_private)
  target_link_libraries(rfbench_hw_librevna PRIVATE rfbench_librevna rfbench_test_support GTest::gtest_main)
  # gtest splits a filter at the first "-": what follows is the negative list
  gtest_discover_tests(
    rfbench_hw_librevna
    TEST_FILTER
    "-LibreVnaHardware.ALibreVnaRunsInARunnerForSixtySeconds:LibreVnaHardware.ALibreVnaMeasuresTheThruOfPortOneToPortTwo:LibreVnaHardware.ALibreVnaPowerSweepOfTheThruStaysFlat:LibreVnaHardware.ALibreVnaSignalIdMovesTheImageLines"
    PROPERTIES LABELS hardware
    TIMEOUT 180
  )
  # the semicolon must reach the generated file escaped, or the list flattens and swallows TIMEOUT
  gtest_discover_tests(
    rfbench_hw_librevna TEST_FILTER "LibreVnaHardware.ALibreVnaRunsInARunnerForSixtySeconds" PROPERTIES LABELS "hardware\;hw_long" TIMEOUT 180
  )
  gtest_discover_tests(
    rfbench_hw_librevna
    TEST_FILTER
    "LibreVnaHardware.ALibreVnaMeasuresTheThruOfPortOneToPortTwo:LibreVnaHardware.ALibreVnaPowerSweepOfTheThruStaysFlat:LibreVnaHardware.ALibreVnaSignalIdMovesTheImageLines"
    PROPERTIES LABELS "hardware_rf"
    TIMEOUT 180
  )
endif ()
