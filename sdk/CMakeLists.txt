# The SDK: one CMake project per library, each in the monorepo layout; transport first, because device links it.
add_subdirectory(transport)
add_subdirectory(device)
add_subdirectory(host)
add_subdirectory(test_support)
add_subdirectory(conformance)
