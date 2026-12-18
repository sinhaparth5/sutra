# Builds the UI (unless SUTRA_SKIP_UI) and turns ui/dist into a C++ table of
# zstd-compressed assets. Sets SUTRA_EMBEDDED_ASSETS to the generated source file.
set(SUTRA_UI_DIR ${CMAKE_SOURCE_DIR}/ui)
set(SUTRA_UI_DIST ${SUTRA_UI_DIR}/dist)
set(SUTRA_EMBEDDED_ASSETS ${CMAKE_BINARY_DIR}/generated/embedded_assets.cpp)

if(SUTRA_SKIP_UI)
  file(GLOB_RECURSE _ui_inputs CONFIGURE_DEPENDS ${SUTRA_UI_DIST}/*)
else()
  find_program(PNPM pnpm REQUIRED)
  # Every source plus every top-level config (tsconfig*, components.json, ...).
  file(GLOB_RECURSE _ui_src CONFIGURE_DEPENDS ${SUTRA_UI_DIR}/src/* ${SUTRA_UI_DIR}/public/*)
  file(GLOB _ui_cfg CONFIGURE_DEPENDS ${SUTRA_UI_DIR}/*.json ${SUTRA_UI_DIR}/*.ts ${SUTRA_UI_DIR}/*.html)
  set(_ui_stamp ${CMAKE_BINARY_DIR}/ui.stamp)
  add_custom_command(
    OUTPUT ${_ui_stamp}
    COMMAND ${PNPM} -C ${SUTRA_UI_DIR} install --frozen-lockfile
    COMMAND ${PNPM} -C ${SUTRA_UI_DIR} build
    COMMAND ${CMAKE_COMMAND} -E touch ${_ui_stamp}
    DEPENDS ${_ui_src} ${_ui_cfg} ${SUTRA_UI_DIR}/pnpm-lock.yaml
    COMMENT "Building UI (pnpm)"
    VERBATIM)
  set(_ui_inputs ${_ui_stamp})
endif()

add_custom_command(
  OUTPUT ${SUTRA_EMBEDDED_ASSETS}
  COMMAND ${CMAKE_COMMAND} -DDIST=${SUTRA_UI_DIST} -DOUT=${SUTRA_EMBEDDED_ASSETS}
          -P ${CMAKE_SOURCE_DIR}/cmake/embed_assets.cmake
  DEPENDS ${_ui_inputs} ${CMAKE_SOURCE_DIR}/cmake/embed_assets.cmake
  COMMENT "Embedding ui/dist"
  VERBATIM)
