# The web GUI of the frozen server: TypeScript bundled by esbuild into <datadir>/rfbench/gui, where the engine finds it; built only with RFBENCH_SERVER=ON and npm
if (NOT RFBENCH_SERVER)
  return()
endif ()
find_program(NPM_EXECUTABLE npm)
if (NOT NPM_EXECUTABLE)
  message(STATUS "The web GUI is left out: it needs npm (Node.js 22.18 or newer)")
  return()
endif ()

set(gui_dir ${PROJECT_BINARY_DIR}/$<CONFIG>/${CMAKE_INSTALL_DATADIR}/rfbench/gui)
set(installed_packages ${CMAKE_CURRENT_SOURCE_DIR}/node_modules/.package-lock.json)
add_custom_command(
  OUTPUT ${installed_packages} COMMAND ${NPM_EXECUTABLE} ci --no-audit --no-fund DEPENDS package.json package-lock.json
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} COMMENT "Installing the GUI's build tools"
)
add_custom_command(
  OUTPUT ${gui_dir}/app.js ${gui_dir}/index.html ${gui_dir}/style.css ${gui_dir}/favicon.svg
  COMMAND node_modules/.bin/esbuild src/main.ts --bundle --format=esm --target=es2022 --log-level=warning $<$<CONFIG:Release>:--minify>
          --outfile=${gui_dir}/app.js
  COMMAND ${CMAKE_COMMAND} -E copy_if_different index.html style.css favicon.svg ${gui_dir}
  DEPENDS ${installed_packages}
          src/main.ts
          src/api.ts
          src/markers.ts
          src/plot.ts
          src/settings.ts
          index.html
          style.css
          favicon.svg
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  COMMENT "Building the GUI"
)
add_custom_target(rfbench_gui ALL DEPENDS ${gui_dir}/app.js ${gui_dir}/index.html ${gui_dir}/style.css ${gui_dir}/favicon.svg)
