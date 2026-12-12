# One directory per device family; a plugin is added here and nowhere else (doc/plugin_guide.md).
add_subdirectory(sim)
add_subdirectory(tinysa)
add_subdirectory(rsa)
add_subdirectory(fsh)
add_subdirectory(librevna)
# The soapy plugin needs SoapySDR; CI installs only ninja and gcc, so it is built only where the package is found
# (doc/plugins/soapy.md §1). Everything else builds without it.
find_package(SoapySDR CONFIG QUIET)
if (SoapySDR_FOUND)
  add_subdirectory(soapy)
endif ()
