# Runs npm ci in the working directory only when the lockfile is newer than the installed one.
if (NOT EXISTS node_modules/.package-lock.json OR NOT "${CMAKE_CURRENT_SOURCE_DIR}/node_modules/.package-lock.json" IS_NEWER_THAN
                                                    "${CMAKE_CURRENT_SOURCE_DIR}/package-lock.json")
  execute_process(COMMAND "${NPM}" ci COMMAND_ERROR_IS_FATAL ANY)
endif ()
