cmake_minimum_required(VERSION 3.20)

# Build a code-only debug cartridge from a linked Wasm module.
if(NOT DEFINED INPUT OR INPUT STREQUAL "" OR NOT EXISTS "${INPUT}" OR IS_DIRECTORY "${INPUT}")
  message(FATAL_ERROR "Specify a linked Wasm input with -DINPUT=FILE")
endif()
get_filename_component(input "${INPUT}" ABSOLUTE)
if(NOT DEFINED OUTPUT)
  get_filename_component(stem "${input}" NAME_WLE)
  set(OUTPUT "${stem}.v32")
endif()
if(NOT OUTPUT MATCHES "[.]v32$")
  message(FATAL_ERROR "Specify a cartridge path ending in .v32 with -DOUTPUT=FILE")
endif()
get_filename_component(output "${OUTPUT}" ABSOLUTE)
get_filename_component(directory "${output}" DIRECTORY)
get_filename_component(stem "${output}" NAME_WLE)

find_program(WASM2VIRCON wasm2vircon REQUIRED)
find_program(V32AS v32as REQUIRED)
find_program(PACKROM packrom REQUIRED)

foreach(tool IN ITEMS WASM2VIRCON V32AS PACKROM)
  if(EXISTS "${${tool}}" AND NOT IS_ABSOLUTE "${${tool}}")
    get_filename_component(${tool} "${${tool}}" ABSOLUTE)
  endif()
endforeach()

set(artifacts "${stem}.asm" "${stem}.vbin" "${stem}.vbin.debug" "${stem}.vbin.sym"
  "${stem}.xml" "${stem}.v32")
foreach(name IN LISTS artifacts)
  if("${directory}/${name}" STREQUAL "${input}" OR IS_DIRECTORY "${directory}/${name}")
    message(FATAL_ERROR "Cannot write cartridge artifact '${directory}/${name}'")
  endif()
endforeach()

# Keep previous artifacts usable when compilation, assembly, or ROM packing fails.
string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef suffix)
set(stage "${directory}/.wasm2vircon-debug-${suffix}")
file(MAKE_DIRECTORY "${stage}")

function(run_step description)
  execute_process(COMMAND ${ARGN} WORKING_DIRECTORY "${stage}"
    RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
  if(NOT status STREQUAL "0")
    file(REMOVE_RECURSE "${stage}")
    message(FATAL_ERROR "${description} failed (${status}):\n${stdout}${stderr}")
  endif()
  if(NOT stderr STREQUAL "")
    message("${stderr}")
  endif()
endfunction()

run_step("wasm2vircon" "${WASM2VIRCON}" ${WASM2VIRCON_OPTIONS} -g -o "${stage}/${stem}.asm" -- "${input}")
run_step("v32as" "${V32AS}" -g "--rom-xml=${stage}/${stem}.xml"
  -o "${stage}/${stem}.vbin" "${stage}/${stem}.asm")
run_step("packrom" "${PACKROM}" -o "${stage}/${stem}.v32" "${stage}/${stem}.xml")

foreach(name IN LISTS artifacts)
  if(NOT EXISTS "${stage}/${name}")
    file(REMOVE_RECURSE "${stage}")
    message(FATAL_ERROR "Debug cartridge build did not produce '${name}'")
  endif()
endforeach()

# Serialize publication for the same output, and publish the cartridge last.
file(LOCK "${directory}/.${stem}.wasm2vircon-debug.lock" GUARD PROCESS TIMEOUT 30 RESULT_VARIABLE lock_status)
if(NOT lock_status STREQUAL "0")
  file(REMOVE_RECURSE "${stage}")
  message(FATAL_ERROR "Could not lock debug cartridge output '${output}': ${lock_status}")
endif()
foreach(name IN LISTS artifacts)
  file(RENAME "${stage}/${name}" "${directory}/${name}")
endforeach()
file(REMOVE_RECURSE "${stage}")
message(STATUS "Built debug cartridge ${output}")
