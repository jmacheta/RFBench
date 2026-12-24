# One directory per device family; a plugin is added here and nowhere else.
add_subdirectory(sim)
add_subdirectory(tinysa)
add_subdirectory(rsa)
add_subdirectory(fsh)
add_subdirectory(librevna)
add_subdirectory(librecal)
add_subdirectory(remote)
add_subdirectory(file)
# The soapy plugin needs SoapySDR; CI installs only ninja and gcc, so it is built only where the package is found. Everything else builds without it.
find_package(SoapySDR CONFIG QUIET)
if (SoapySDR_FOUND)
  add_subdirectory(soapy)
endif ()
