cmake_minimum_required(VERSION 3.20)

get_filename_component(source_dir "${CMAKE_CURRENT_LIST_DIR}" DIRECTORY)
set(WASM2VIRCON_VERSION "${PROJECT_VERSION}")
# A source archive can sit inside an unrelated Git checkout.
if(GIT_EXECUTABLE AND EXISTS "${source_dir}/.git")
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
    WORKING_DIRECTORY "${source_dir}"
    RESULT_VARIABLE status OUTPUT_VARIABLE revision
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(status STREQUAL "0" AND revision MATCHES "^[0-9a-f]+$")
    string(APPEND WASM2VIRCON_VERSION "+${revision}")
  endif()
endif()

# configure_file leaves the header timestamp alone when the version matches.
configure_file("${CMAKE_CURRENT_LIST_DIR}/wasm2vircon_version.h.in" "${VERSION_HEADER}" @ONLY)
