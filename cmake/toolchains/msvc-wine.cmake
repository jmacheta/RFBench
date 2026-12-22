# Cross build of the Windows x64 binaries from Linux: MSVC under Wine (msvc-wine). The MSVC environment variable or
# cache variable names its directory; the built programs run under Wine too, so the tests are discovered and run here.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

if (DEFINED ENV{MSVC_WINE})
  set(msvc_wine "$ENV{MSVC_WINE}")
else ()
  set(msvc_wine "$ENV{HOME}/.local/opt/msvc")
endif ()
set(CMAKE_C_COMPILER "${msvc_wine}/bin/x64/cl")
set(CMAKE_CXX_COMPILER "${msvc_wine}/bin/x64/cl")
set(CMAKE_LINKER "${msvc_wine}/bin/x64/link")
set(CMAKE_AR "${msvc_wine}/bin/x64/lib")
set(CMAKE_RC_COMPILER "${msvc_wine}/bin/x64/rc")
set(CMAKE_MT "${msvc_wine}/bin/x64/mt")

# only what the MSVC directory holds: never a library or package of the Linux host
set(CMAKE_FIND_ROOT_PATH "${msvc_wine}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# the debug and release C++ runtimes are not part of a Wine prefix
file(GLOB msvc_wine_redist "${msvc_wine}/VC/Redist/MSVC/*")
file(GLOB msvc_wine_runtime_dirs
     "${msvc_wine_redist}/debug_nonredist/x64/Microsoft.*.DebugCRT"
     "${msvc_wine_redist}/x64/Microsoft.*.CRT"
     "${msvc_wine}/Windows Kits/10/bin/*/x64/ucrt")
list(JOIN msvc_wine_runtime_dirs "\;" msvc_wine_path)
set(CMAKE_CROSSCOMPILING_EMULATOR env "WINEPATH=${msvc_wine_path}" WINEDEBUG=-all wine)
list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/msvc-wine-modules")
