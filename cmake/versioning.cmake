# get_version_string
# Derives the version string from a base version and the state of the working tree.
#
# Signature:
#   get_version_string(<version_out> VERSION <base-version> [LABEL <label>])
#
# Parameters:
# - version_out: variable set to the version string, e.g.:
#     "1.2.5"             -- clean working tree
#     "1.2.5-alpha"       -- same, with LABEL "alpha"
#     "1.2.5+dirty"       -- uncommitted local changes at configure time
#     "1.2.5-alpha+dirty" -- combination of the above
#     "1.2.5+dirty"       -- also used when git is unavailable (no git executable, or PROJECT_SOURCE_DIR isn't a git
#                            checkout, e.g. a source tarball): a clean tree can't be proven, so it's never reported
# - VERSION (required): base version, e.g. "1.2.5".
# - LABEL (optional): extra tag inserted as a semver prerelease component, e.g. "alpha", "rc1".
#
# The state is read when CMake configures: changes made after the last configure are not seen.
function (get_version_string version_out)
  set(oneValueArgs VERSION LABEL)
  cmake_parse_arguments(arg "" "${oneValueArgs}" "" ${ARGN})

  if (NOT arg_VERSION)
    message(FATAL_ERROR "get_version_string: VERSION is required")
  endif ()

  set(version_string "${arg_VERSION}")
  if (arg_LABEL)
    string(APPEND version_string "-${arg_LABEL}")
  endif ()

  find_package(Git QUIET)
  if (GIT_FOUND)
    execute_process(
      COMMAND ${GIT_EXECUTABLE} -C ${PROJECT_SOURCE_DIR} describe --dirty --always OUTPUT_VARIABLE describe_output OUTPUT_STRIP_TRAILING_WHITESPACE
      RESULT_VARIABLE describe_result
    )
  endif ()

  if (NOT GIT_FOUND OR NOT describe_result EQUAL 0)
    message(WARNING "Could not determine git version info for ${PROJECT_SOURCE_DIR}: treating as an unreleased, dirty build")
    string(APPEND version_string "+dirty")
  elseif (describe_output MATCHES "-dirty$")
    string(APPEND version_string "+dirty")
  endif ()

  set(${version_out} "${version_string}" PARENT_SCOPE)
endfunction ()
