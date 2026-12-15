# The SDK: one CMake project per library, each in the monorepo layout (doc/architecture.md#project-layout); transport
# first, because device links it.
add_subdirectory(transport)
add_subdirectory(device)
add_subdirectory(test_support)
add_subdirectory(conformance)
