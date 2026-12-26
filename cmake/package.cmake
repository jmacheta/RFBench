# The release archive: `cpack -C Release` in the build directory, or `cmake --install <build> --config Release --component rfbench`.
# rfb finds plugins/, webui/ and rfb-plugin-host beside itself, so the archive runs from any directory.
if (NOT PROJECT_IS_TOP_LEVEL)
  return()
endif ()

install(TARGETS rfb rfb-plugin-host RUNTIME DESTINATION . COMPONENT rfbench)
install(DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/webui/" DESTINATION webui COMPONENT rfbench)
install(FILES doc/running.md DESTINATION . COMPONENT rfbench RENAME README.md)
install(FILES LICENSE.txt DESTINATION . COMPONENT rfbench)

# <name in licenses/>=<file>
foreach (
  entry IN
  ITEMS "argparse=${argparse_SOURCE_DIR}/LICENSE"
        "civetweb=${civetweb_SOURCE_DIR}/LICENSE.md"
        "nlohmann_json=${nlohmann_json_SOURCE_DIR}/LICENSE.MIT"
        "pocketfft=${pocketfft_SOURCE_DIR}/LICENSE.md"
        "spdlog=${spdlog_SOURCE_DIR}/LICENSE"
        "svelte=${CMAKE_SOURCE_DIR}/webui/node_modules/svelte/LICENSE.md"
        "uplot=${CMAKE_SOURCE_DIR}/webui/node_modules/uplot/LICENSE"
        "ibm-plex-sans=${CMAKE_SOURCE_DIR}/webui/public/fonts/OFL.txt"
)
  string(REGEX MATCH "^([^=]+)=(.+)$" matched "${entry}")
  install(FILES "${CMAKE_MATCH_2}" DESTINATION licenses COMPONENT rfbench RENAME "${CMAKE_MATCH_1}.txt")
endforeach ()

# Linux: made by packaging/build_sdr.sh; Windows: an unpacked PothosSDR
set(RFBENCH_SDR "" CACHE PATH "SoapySDR, its LimeSDR and PlutoSDR modules and their libraries, to go into the archive")
if (RFBENCH_SDR)
  set(soapy_modules lib/SoapySDR/modules0.8)
  if (WIN32)
    install(FILES "${RFBENCH_SDR}/${soapy_modules}/LMS7Support.dll" "${RFBENCH_SDR}/${soapy_modules}/PlutoSDRSupport.dll" DESTINATION ${soapy_modules}
            COMPONENT rfbench
    )
    install(FILES packaging/sources_windows.txt DESTINATION licenses COMPONENT rfbench RENAME SOURCES.txt)
    # beside plugins/, where SoapySDR.dll looks for lib/SoapySDR
    install(FILES "${RFBENCH_SDR}/bin/SoapySDR.dll" DESTINATION plugins COMPONENT rfbench)
    foreach (library IN ITEMS LimeSuite libiio libad9361 libusb-1.0)
      install(FILES "${RFBENCH_SDR}/bin/${library}.dll" DESTINATION . COMPONENT rfbench)
    endforeach ()
    foreach (entry IN ITEMS SoapySDR/LICENSE_1_0.txt LimeSuite/COPYING SoapyPlutoSDR/LICENSE libiio/COPYING.txt libad9361/LICENSE libxml2/Copyright)
      get_filename_component(library "${entry}" DIRECTORY)
      install(FILES "${RFBENCH_SDR}/licenses/${entry}" DESTINATION licenses COMPONENT rfbench RENAME "${library}.txt")
    endforeach ()
  else ()
    install(DIRECTORY "${RFBENCH_SDR}/${soapy_modules}" DESTINATION lib/SoapySDR COMPONENT rfbench)
    file(GLOB sdr_libraries "${RFBENCH_SDR}/lib/*.so.*")
    install(FILES ${sdr_libraries} DESTINATION lib COMPONENT rfbench)
    install(DIRECTORY "${RFBENCH_SDR}/licenses" DESTINATION . COMPONENT rfbench)
  endif ()
endif ()

if (WIN32)
  # the Visual C++ runtime
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_COMPONENT rfbench)
  include(InstallRequiredSystemLibraries)
  set(package_system windows-x64)
  set(CPACK_GENERATOR ZIP)
else ()
  install(FILES packaging/60-rfbench.rules DESTINATION udev COMPONENT rfbench)
  # GCC 16's runtime, newer than that of the distributions
  foreach (library IN ITEMS libstdc++.so.6 libgcc_s.so.1)
    execute_process(
      COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=${library} OUTPUT_VARIABLE found OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY
    )
    file(REAL_PATH "${found}" found)
    install(FILES "${found}" DESTINATION lib COMPONENT rfbench RENAME ${library})
  endforeach ()
  set_target_properties(rfb rfb-plugin-host PROPERTIES INSTALL_RPATH "$ORIGIN/lib")
  string(REPLACE aarch64 arm64 package_architecture "${CMAKE_SYSTEM_PROCESSOR}")
  set(package_system linux-${package_architecture})
  set(CPACK_GENERATOR TGZ)
  set(CPACK_STRIP_FILES ON)
endif ()

set(CPACK_PACKAGE_FILE_NAME rfbench-${RFBench_VERSION}-${package_system})
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/package")
set(CPACK_COMPONENTS_ALL rfbench)
set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
set(CPACK_COMPONENT_INCLUDE_TOPLEVEL_DIRECTORY ON)
set(CPACK_COMPONENTS_GROUPING ALL_COMPONENTS_IN_ONE)
include(CPack)
