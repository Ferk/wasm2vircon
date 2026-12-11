# End-to-end checks for DWARF-tolerant input and source-level diagnostics.

foreach(variable IN ITEMS TOOL WASM_AS ASSEMBLE FIXTURE_GENERATOR TESTS_DIR)
  if(NOT DEFINED ${variable})
    message(FATAL_ERROR "dwarf-input-test.cmake requires ${variable}")
  endif()
endforeach()

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef suffix)
set(work "${CMAKE_CURRENT_BINARY_DIR}/wasm2vircon-dwarf-${suffix}")
file(MAKE_DIRECTORY "${work}")

# Generates one core module and an otherwise identical module carrying DWARF.
execute_process(COMMAND "${WASM_AS}" "${TESTS_DIR}/dwarf/accepted.wat" --debuginfo -o "${work}/plain.wasm"
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "cannot assemble DWARF base fixture: ${error}")
endif()
execute_process(COMMAND "${FIXTURE_GENERATOR}" "${work}/plain.wasm" "${work}/debug.wasm"
  RESULT_VARIABLE result)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "cannot append DWARF fixture sections")
endif()

execute_process(COMMAND "${TOOL}" --validate-only "${work}/debug.wasm" --entry main
  RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "DWARF-bearing module was rejected: ${error}")
endif()
string(FIND "${output}" "validation passed" found)
if(found EQUAL -1)
  message(FATAL_ERROR "DWARF validation did not report success")
endif()

execute_process(COMMAND "${TOOL}" "${work}/plain.wasm" --entry main -o "${work}/plain.asm"
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "plain fixture translation failed: ${error}")
endif()
execute_process(COMMAND "${TOOL}" "${work}/debug.wasm" --entry main -o "${work}/debug.asm"
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "DWARF fixture translation failed: ${error}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${work}/plain.asm" "${work}/debug.asm"
  RESULT_VARIABLE result)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "stripped and DWARF-bearing inputs generated different assembly")
endif()
execute_process(COMMAND "${ASSEMBLE}" -o "${work}/debug.vbin" "${work}/debug.asm"
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "DWARF fixture assembly failed: ${error}")
endif()

# The inspection report exposes sections and the recovered function source.
execute_process(COMMAND "${TOOL}" --report-profile "${work}/debug.wasm"
  RESULT_VARIABLE result OUTPUT_VARIABLE profile ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "DWARF profile report failed: ${error}")
endif()
foreach(fragment IN ITEMS
    "DWARF: 3 custom sections filtered before Binaryen"
    ".debug_info .debug_line reloc..debug_line"
    "source=fixture.zig:37:0"
    "0x00000003 fixture.zig:37:0"
    "0x00000008 fixture.zig:38:0"
    "0x00000012 fixture.zig:42:0")
  string(FIND "${profile}" "${fragment}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "DWARF profile report is missing: ${fragment}")
  endif()
endforeach()

function(run_checked)
  execute_process(COMMAND ${ARGV} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "${ARGV} failed (${result}):\n${output}${error}")
  endif()
endfunction()

function(run_debug_simulator marked commands)
  if(NOT EXISTS "${marked}.v32")
    get_filename_component(binary_name "${marked}.vbin" NAME)
    file(WRITE "${marked}.xml"
      "<rom-definition version=\"1.0\"><rom type=\"cartridge\" title=\"DWARF Test\" version=\"1.0\"/><binary path=\"${binary_name}\"/><textures/><sounds/></rom-definition>\n")
    run_checked("${PACKROM}" -o "${marked}.v32" "${marked}.xml")
  endif()
  file(WRITE "${marked}.commands" "${commands}")
  execute_process(COMMAND "${V32SIM}" --batch --errorcheck --exit-status --fast
    --cart-c-debug "${marked}.vbin.debug" --fixed-clock --seed=1 --max-frames=120
    --biosfile "${V32SIM_BIOS}" --entry-point 0x10000004 ${ARGN} "${marked}.v32"
    INPUT_FILE "${marked}.commands" TIMEOUT 20
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
  string(APPEND output "${error}")
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "v32sim failed (${result}):\n${output}")
  endif()
  set(output "${output}" PARENT_SCOPE)
endfunction()

# Both backend presets and input normalization preserve the verified statement rows.
foreach(level IN ITEMS 0 2)
  set(marked "${work}/marked-O${level}")
  set(unmarked "${work}/unmarked-O${level}")
  set(extra_passes)
  if(level EQUAL 2)
    set(extra_passes -fconstant-propagation -fdead-register-writes -fframe-trimming -fcall-clobbers -fspill-compaction)
  endif()
  run_checked("${TOOL}" ${extra_passes} -g0 "-O${level}" -g --input-optimization=locals --check-ir
    "--dump-ir=${marked}.ir" --dump-after=lowering "${work}/debug.wasm" -o "${marked}.asm")
  run_checked("${TOOL}" ${extra_passes} -g "-O${level}" -g0 --input-optimization=locals "${work}/debug.wasm" -o "${unmarked}.asm")
  foreach(file IN ITEMS "${marked}.asm" "${marked}.ir")
    file(READ "${file}" assembly)
    foreach(fragment IN ITEMS ";@lang wasm" ";@src -" ";@src fixture.zig:37:0"
        "__function_main:" ";@fn __function_main"
        ";@src fixture.zig:38:0" ";@src fixture.zig:42:0" "__function_worker:")
      string(FIND "${assembly}" "${fragment}" found)
      if(found EQUAL -1)
        message(FATAL_ERROR "${file} is missing: ${fragment}")
      endif()
    endforeach()
  endforeach()
  file(READ "${unmarked}.asm" assembly)
  if(assembly MATCHES ";@" OR assembly MATCHES "__function_")
    message(FATAL_ERROR "-g0 left debug records in ${unmarked}.asm")
  endif()
  run_checked("${ASSEMBLE}" -o "${marked}.official.vbin" "${marked}.asm")
  run_checked("${ASSEMBLE}" -o "${unmarked}.vbin" "${unmarked}.asm")
  run_checked("${CMAKE_COMMAND}" -E compare_files "${marked}.official.vbin" "${unmarked}.vbin")
  if(V32AS)
    run_checked("${V32AS}" -g -o "${marked}.vbin" "${marked}.asm")
    run_checked("${CMAKE_COMMAND}" -E compare_files "${marked}.vbin" "${unmarked}.vbin")
    file(READ "${marked}.vbin.debug" sidecar)
    if(NOT sidecar MATCHES "0x20000000,-,0" OR NOT sidecar MATCHES "fixture.zig,37,main" OR
        NOT sidecar MATCHES "fixture.zig,38,main")
      message(FATAL_ERROR "unexpected V32DBG sidecar:\n${sidecar}")
    endif()
    if(V32SIM AND V32SIM_BIOS AND PACKROM)
      run_debug_simulator("${marked}" "break fixture.zig:37\ncontinue\nset mode = src\nstep\nstep\nbt\nquit\n")
      if(NOT output MATCHES "triggered on .*fixture.zig:37" OR
          NOT output MATCHES "\\[step\\] fixture.zig:38[^\n]*\n\\[step\\] fixture.zig:42" OR
          NOT output MATCHES "#0 +worker" OR NOT output MATCHES "#1 +main")
        message(FATAL_ERROR "v32sim did not step within the caller and into the callee:\n${output}")
      endif()
    endif()
  endif()
endforeach()

run_checked("${WASM_AS}" --debuginfo "${TESTS_DIR}/dwarf/named-locals.wat" -o "${work}/named-locals.wasm")
foreach(level IN ITEMS 0 2)
  set(named "${work}/named-locals-O${level}")
  run_checked("${TOOL}" -g "-O${level}" --check-ir "${work}/named-locals.wasm" -o "${named}.asm")
  run_checked("${TOOL}" "-O${level}" "${work}/named-locals.wasm" -o "${named}-plain.asm")
  run_checked("${ASSEMBLE}" -o "${named}.vbin" "${named}.asm")
  run_checked("${ASSEMBLE}" -o "${named}-plain.vbin" "${named}-plain.asm")
  run_checked("${CMAKE_COMMAND}" -E compare_files "${named}.vbin" "${named}-plain.vbin")
  file(READ "${named}.asm" assembly)
  if(NOT assembly MATCHES ";@var value loc=BP[+]4 type=int" OR
      NOT assembly MATCHES ";@var scale loc=BP[+]5 type=float" OR assembly MATCHES ";@var wide ")
    message(FATAL_ERROR "incorrect scalar parameter locations at -O${level}")
  endif()
  if((level EQUAL 0 AND NOT assembly MATCHES ";@var sum loc=BP-1 type=int") OR
      (level EQUAL 2 AND assembly MATCHES ";@var sum "))
    message(FATAL_ERROR "incorrect local visibility at -O${level}")
  endif()
  if(V32AS AND V32SIM AND V32SIM_BIOS AND PACKROM AND level EQUAL 0)
    run_checked("${V32AS}" -g -o "${named}.vbin" "${named}.asm")
    run_debug_simulator("${named}" "watch GPU_DrawingPointY == 888\ncontinue\ninfo locals\nquit\n")
    if(NOT output MATCHES "value = 37" OR NOT output MATCHES "scale = 1[.]5" OR NOT output MATCHES "sum = 42")
      message(FATAL_ERROR "v32sim did not recover the frame values:\n${output}")
    endif()
  endif()
endforeach()

if(V32AS AND PACKROM)
  get_filename_component(recipe "${TESTS_DIR}/../tools/build-debug-cartridge.cmake" ABSOLUTE)
  set(built "${work}/recipe output/fixture")
  set(recipe_args "-DINPUT=${work}/debug.wasm" "-DOUTPUT=${built}.v32"
    "-DWASM2VIRCON=${TOOL}" "-DV32AS=${V32AS}")
  run_checked("${CMAKE_COMMAND}" ${recipe_args} "-DPACKROM=${PACKROM}" -P "${recipe}")
  run_checked("${CMAKE_COMMAND}" -E compare_files "${built}.vbin" "${work}/debug.vbin")
  file(READ "${built}.xml" definition)
  if(NOT definition MATCHES "path=\"fixture.vbin\"")
    message(FATAL_ERROR "generated XML does not reference the published binary")
  endif()
  if(V32SIM AND V32SIM_BIOS)
    run_debug_simulator("${built}" "break fixture.zig:37\ncontinue\nbt\nquit\n")
    if(NOT output MATCHES "triggered on .*fixture.zig:37" OR NOT output MATCHES "#0 +main")
      message(FATAL_ERROR "generated cartridge did not resolve its source breakpoint:\n${output}")
    endif()
  endif()
  file(SHA256 "${built}.v32" cartridge_hash)
  file(SHA256 "${built}.vbin.debug" debug_hash)
  execute_process(COMMAND "${CMAKE_COMMAND}" ${recipe_args} "-DPACKROM=${CMAKE_COMMAND}" -P "${recipe}"
    RESULT_VARIABLE status OUTPUT_QUIET ERROR_VARIABLE error)
  file(SHA256 "${built}.v32" after_cartridge_hash)
  file(SHA256 "${built}.vbin.debug" after_debug_hash)
  if(status EQUAL 0 OR NOT error MATCHES "packrom failed" OR
      NOT after_cartridge_hash STREQUAL cartridge_hash OR NOT after_debug_hash STREQUAL debug_hash)
    message(FATAL_ERROR "failed packing did not preserve the previous cartridge and debug information")
  endif()
endif()

# A relative path uses the source-root map. A partial filename is not a prefix.
run_checked("${TOOL}" -g "--debug-prefix-map=.=source" "--debug-prefix-map=fixture=wrong"
  "${work}/debug.wasm" -o "${work}/root-map.asm")
file(READ "${work}/root-map.asm" assembly)
if(NOT assembly MATCHES ";@src source/fixture.zig:38:" OR assembly MATCHES ";@src wrong")
  message(FATAL_ERROR "relative source-root map did not respect path boundaries")
endif()

# Linked Clang output uses padded immediates for the call and static data accesses.
if(CLANG AND WASM_LD)
  run_checked("${CLANG}" --target=wasm32 -gdwarf-4 -O0 -c
    "-fdebug-prefix-map=${TESTS_DIR}=/foreign/checkout" "${TESTS_DIR}/dwarf/clang-stepping.c" -o "${work}/clang-stepping.o")
  run_checked("${WASM_LD}" --no-entry --export=debug_entry
    -o "${work}/clang-stepping.wasm" "${work}/clang-stepping.o")
  run_checked("${WASM_LD}" --no-entry --export=debug_entry --strip-debug
    -o "${work}/clang-stripped.wasm" "${work}/clang-stepping.o")
  file(READ "${work}/clang-stepping.wasm" linked HEX)
  if(NOT linked MATCHES "10[89abcdef][0-9a-f]80808000")
    message(FATAL_ERROR "linked Clang fixture lacks a padded call immediate")
  endif()
  foreach(level IN ITEMS 0 2)
    set(marked "${work}/clang-O${level}")
    run_checked("${TOOL}" -g "-O${level}" --check-ir --entry debug_entry
      "${work}/clang-stepping.wasm" -o "${marked}.asm")
    file(READ "${marked}.asm" assembly)
    foreach(line IN ITEMS 8 9 10)
      if(NOT assembly MATCHES ";@src [^\n]*clang-stepping[.]c:${line}:")
        message(FATAL_ERROR "${marked}.asm is missing Clang's statement at line ${line}")
      endif()
    endforeach()
    if(V32AS AND V32SIM AND V32SIM_BIOS AND PACKROM)
      run_checked("${V32AS}" -g -o "${marked}.vbin" "${marked}.asm")
      run_debug_simulator("${marked}" "break clang-stepping.c:8\ncontinue\nset mode = src\nnext\nnext\nbt\nquit\n")
      if(NOT output MATCHES "triggered on .*clang-stepping[.]c:8" OR
          NOT output MATCHES "clang-stepping[.]c:9[^\n]*debug_entry" OR
          NOT output MATCHES "clang-stepping[.]c:10[^\n]*debug_entry")
        message(FATAL_ERROR "v32sim did not step across the Clang caller's statements:\n${output}")
      endif()

      # A source breakpoint and the stripped code symbol resolve to the same PC.
      set(stripped "${marked}-stripped")
      run_checked("${TOOL}" -g "-O${level}" --check-ir --entry debug_entry
        "${work}/clang-stripped.wasm" -o "${stripped}.asm")
      run_checked("${V32AS}" -g -o "${stripped}.vbin" "${stripped}.asm")
      run_checked("${CMAKE_COMMAND}" -E compare_files "${marked}.vbin" "${stripped}.vbin")
      run_debug_simulator("${marked}" "break debug_entry\ncontinue\nbt\nquit\n")
      if(NOT output MATCHES "triggered on (0x[0-9A-Fa-f]+)" OR NOT output MATCHES "#0 +debug_entry")
        message(FATAL_ERROR "${marked}.v32 did not break at debug_entry and show its name:\n${output}")
      endif()
      string(REGEX MATCH "triggered on (0x[0-9A-Fa-f]+)" hit "${output}")
      set(dwarf_address "${CMAKE_MATCH_1}")
      file(READ "${stripped}.vbin.sym" symbols)
      if(NOT symbols MATCHES "F,debug_entry,${dwarf_address},[1-9][0-9]*,")
        message(FATAL_ERROR "${stripped}.vbin.sym is missing the debug_entry symbol at ${dwarf_address}")
      endif()
      run_debug_simulator("${stripped}" "continue\n" "--expect-reach=debug_entry")
      if(NOT output MATCHES "EXPECT REACHED debug_entry .*ip=${dwarf_address}")
        message(FATAL_ERROR "v32sim did not reach the stripped function at ${dwarf_address}:\n${output}")
      endif()
    endif()
  endforeach()

  set(relocated "${work}/relocated source")
  file(MAKE_DIRECTORY "${relocated}")
  file(COPY "${TESTS_DIR}/dwarf/clang-stepping.c" DESTINATION "${relocated}")
  set(mapped "${work}/mapped")
  run_checked("${TOOL}" -g --entry debug_entry
    "--debug-prefix-map=/foreign/checkout/dwarf-other=${work}/wrong"
    "--debug-prefix-map=/foreign/checkout/dwarf=${work}/old"
    --debug-prefix-map "/foreign/checkout/dwarf/=${relocated}"
    "--debug-prefix-map=/foreign/checkout=${work}/less-specific"
    "--dump-ir=${mapped}.ir" --dump-after=lowering "${work}/clang-stepping.wasm" -o "${mapped}.asm")
  foreach(file IN ITEMS "${mapped}.asm" "${mapped}.ir")
    file(READ "${file}" assembly)
    string(FIND "${assembly}" ";@src ${relocated}/clang-stepping.c:9:" found)
    if(found EQUAL -1 OR assembly MATCHES ";@src /foreign/checkout")
      message(FATAL_ERROR "${file} did not remap the DWARF source path")
    endif()
  endforeach()
  run_checked("${ASSEMBLE}" -o "${mapped}.official.vbin" "${mapped}.asm")
  run_checked("${ASSEMBLE}" -o "${work}/clang-unmapped.vbin" "${work}/clang-O2.asm")
  run_checked("${CMAKE_COMMAND}" -E compare_files "${mapped}.official.vbin" "${work}/clang-unmapped.vbin")
  if(V32AS AND V32SIM AND V32SIM_BIOS AND PACKROM)
    run_checked("${V32AS}" -g -o "${mapped}.vbin" "${mapped}.asm")
    run_checked("${CMAKE_COMMAND}" -E compare_files "${mapped}.vbin" "${work}/clang-O2.vbin")
    run_debug_simulator("${mapped}" "break clang-stepping.c:9\ncontinue\nlist\nquit\n")
    string(FIND "${output}" "result = increment(result);" found)
    if(found EQUAL -1 OR output MATCHES "cannot read the source file")
      message(FATAL_ERROR "v32sim could not list the relocated source:\n${output}")
    endif()
  endif()
endif()

# Recover scalar parameter names from a separate linked DWARF compilation unit.
if(CLANG AND WASM_LD)
  set(parameters "${work}/clang-parameters")
  run_checked("${CLANG}" --target=wasm32 -gdwarf-4 -O0 -ffreestanding -c
    "${TESTS_DIR}/dwarf/clang-parameters-entry.c" -o "${parameters}-entry.o")
  foreach(frontend_level IN ITEMS 0 1)
    set(linked "${parameters}-O${frontend_level}")
    run_checked("${CLANG}" --target=wasm32 -gdwarf-4 "-O${frontend_level}" -ffreestanding -c
      "${TESTS_DIR}/dwarf/clang-parameters.c" -o "${linked}.o")
    run_checked("${WASM_LD}" --no-entry --export=debug_entry -o "${linked}.wasm"
      "${parameters}-entry.o" "${linked}.o")
    run_checked("${TOOL}" -g -O0 --input-optimization=none --entry debug_entry
      "${linked}.wasm" -o "${linked}.asm")
    file(READ "${linked}.asm" assembly)
    if(frontend_level EQUAL 0)
      if(assembly MATCHES ";@var (value|scale|mask) ")
        message(FATAL_ERROR "Clang's linear-memory frame parameters were exposed as native slots")
      endif()
      continue()
    endif()
    foreach(record IN ITEMS "value loc=BP+2 type=int" "scale loc=BP+3 type=float" "mask loc=BP+4 type=uint")
      string(FIND "${assembly}" ";@var ${record}" found)
      if(found EQUAL -1)
        message(FATAL_ERROR "linked Clang DWARF is missing a scalar parameter: ${record}")
      endif()
    endforeach()
    if(assembly MATCHES ";@var (sum|ratio) ")
      message(FATAL_ERROR "a Wasm operand-stack variable was exposed as a native slot")
    endif()
    if(V32AS AND V32SIM AND V32SIM_BIOS AND PACKROM)
      run_checked("${V32AS}" -g -o "${linked}.vbin" "${linked}.asm")
      run_debug_simulator("${linked}" "watch GPU_DrawingPointY == 888\ncontinue\ninfo locals\nquit\n")
      if(NOT output MATCHES "value = 37" OR NOT output MATCHES "scale = 1\\.5" OR
          NOT output MATCHES "mask = 2147483648")
        message(FATAL_ERROR "v32sim did not display the linked DWARF parameters:\n${output}")
      endif()
    endif()
  endforeach()

  # Clang uses the operand stack during the assignment. Afterwards the
  # updated value can return to the parameter or occupy a separate Wasm local.
  foreach(fixture IN ITEMS ranged moving)
    set(later_slot BP+2)
    if(fixture STREQUAL moving)
      set(later_slot BP-1)
    endif()
    set(ranged "${work}/clang-${fixture}-parameter")
    run_checked("${CLANG}" --target=wasm32 -gdwarf-4 -O1 -ffreestanding -c
      "${TESTS_DIR}/dwarf/clang-${fixture}-parameter.c" -o "${ranged}.o")
    run_checked("${WASM_LD}" --no-entry --export=debug_entry -o "${ranged}.wasm"
      "${parameters}-entry.o" "${ranged}.o")
    foreach(level IN ITEMS 0 2)
      run_checked("${TOOL}" -g "-O${level}" --input-optimization=none --entry debug_entry --check-ir
        "${ranged}.wasm" -o "${ranged}-O${level}.asm")
    endforeach()
    file(READ "${ranged}-O0.asm" assembly)
    string(FIND "${assembly}" ";@var value loc=BP+2 type=int" first_home)
    string(FIND "${assembly}" ";@var value loc=- type=int optimized-out" first_gap)
    if(first_home LESS 0 OR first_gap LESS first_home)
      message(FATAL_ERROR "missing the initial parameter location and unavailable range")
    endif()
    string(SUBSTRING "${assembly}" ${first_gap} -1 after_gap)
    string(FIND "${after_gap}" ";@var value loc=${later_slot} type=int" restored)
    if(restored LESS 0)
      message(FATAL_ERROR "missing the restored parameter location")
    endif()
    file(READ "${ranged}-O2.asm" optimized)
    if(optimized MATCHES ";@var value ")
      message(FATAL_ERROR "ranged parameter location was emitted with backend passes enabled")
    endif()
    if(V32AS AND V32SIM AND V32SIM_BIOS AND PACKROM)
      run_checked("${V32AS}" -g -o "${ranged}.vbin" "${ranged}-O0.asm")
      file(READ "${ranged}.vbin.vars" variables)
      string(REGEX MATCH "var,(0x[0-9A-Fa-f]+),[^,]+,value,-,int,optimized-out," gap "${variables}")
      if(NOT gap)
        message(FATAL_ERROR "v32as lost the unavailable parameter range:\n${variables}")
      endif()
      set(gap_address "${CMAKE_MATCH_1}")
      run_debug_simulator("${ranged}" "break ${gap_address}\ncontinue\ninfo locals\nquit\n")
      if(NOT output MATCHES "value = <optimized out>")
        message(FATAL_ERROR "v32sim exposed a value inside the unavailable range:\n${output}")
      endif()
      set(drawing_points 885 888)
      set(parameter_values 37 42)
      foreach(y expected IN ZIP_LISTS drawing_points parameter_values)
        run_debug_simulator("${ranged}" "watch GPU_DrawingPointY == ${y}\ncontinue\ninfo locals\nquit\n")
        if(NOT output MATCHES "value = ${expected}")
          message(FATAL_ERROR "v32sim did not recover the parameter at drawing point ${y}:\n${output}")
        endif()
        if(fixture STREQUAL moving AND y EQUAL 888 AND NOT output MATCHES "original = 37")
          message(FATAL_ERROR "v32sim did not recover the function-scope local:\n${output}")
        endif()
      endforeach()
    endif()
  endforeach()

  set(scoped "${work}/clang-scoped-locals")
  run_checked("${CLANG}" --target=wasm32 -gdwarf-4 -O1 -ffreestanding -c
    "${TESTS_DIR}/dwarf/clang-scoped-locals.c" -o "${scoped}.o")
  run_checked("${WASM_LD}" --no-entry --export=debug_entry -o "${scoped}.wasm"
    "${parameters}-entry.o" "${scoped}.o")
  run_checked("${TOOL}" -g -O0 --input-optimization=none --entry debug_entry --check-ir
    "${scoped}.wasm" -o "${scoped}.asm")
  if(V32AS AND V32SIM AND V32SIM_BIOS AND PACKROM)
    run_checked("${V32AS}" -g -o "${scoped}.vbin" "${scoped}.asm")
    file(READ "${scoped}.vbin.vars" variables)
    string(REGEX MATCH "var,(0x[0-9A-Fa-f]+),[^,]+,value,-,int,optimized-out,3,worker" gap "${variables}")
    if(NOT gap)
      message(FATAL_ERROR "missing the unavailable variable in the innermost scope:\n${variables}")
    endif()
    run_debug_simulator("${scoped}" "break ${CMAKE_MATCH_1}\ncontinue\ninfo locals\nquit\n")
    if(NOT output MATCHES "value = <optimized out>" OR output MATCHES "value = (42|37)")
      message(FATAL_ERROR "the unavailable inner value did not shadow its enclosing declarations:\n${output}")
    endif()
    set(scope_lines 12 14 16)
    set(scope_values 101 42 37)
    foreach(line expected IN ZIP_LISTS scope_lines scope_values)
      run_debug_simulator("${scoped}" "break clang-scoped-locals.c:${line}\ncontinue\ninfo locals\nquit\n")
      string(REGEX MATCHALL "value = [^\n]*" shown "${output}")
      if(NOT shown MATCHES "^value = ${expected} " OR shown MATCHES ";")
        message(FATAL_ERROR "incorrect visible declaration at line ${line}:\n${output}")
      endif()
    endforeach()
  endif()
endif()

# Names that collide under v32sim's case-insensitive lookup use unique indices.
file(READ "${TESTS_DIR}/dwarf/accepted.wat" collision)
string(REPLACE "$worker" "$Main" collision "${collision}")
file(WRITE "${work}/collision.wat" "${collision}")
run_checked("${WASM_AS}" "${work}/collision.wat" --debuginfo -o "${work}/collision.wasm")
run_checked("${TOOL}" -g --check-ir "${work}/collision.wasm" -o "${work}/collision.asm")
file(READ "${work}/collision.asm" assembly)
if(NOT assembly MATCHES "__function_wasm_function_0:" OR NOT assembly MATCHES "__function_wasm_function_1:")
  message(FATAL_ERROR "case-insensitive debug name collision did not fall back to unique indices")
endif()

# CSE removes the add of zero in main. Only the unchanged worker keeps its mapping.
run_checked("${TOOL}" -g --input-optimization=cse "${work}/debug.wasm" -o "${work}/after-cse.asm")
file(READ "${work}/after-cse.asm" after)
if(after MATCHES ";@src fixture.zig:38" OR NOT after MATCHES ";@src fixture.zig:37" OR
    NOT after MATCHES ";@src fixture.zig:42")
  message(FATAL_ERROR "rewritten function did not fall back to its DWARF anchor")
endif()

execute_process(COMMAND "${TOOL}" -g "${work}/plain.wasm" -o "${work}/stripped.asm"
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0 OR NOT error MATCHES "\\[debug-info\\].*no usable DWARF locations")
  message(FATAL_ERROR "stripped debug output is missing the fallback diagnostic:\n${error}")
endif()

run_checked("${FIXTURE_GENERATOR}" "${work}/plain.wasm" "${work}/unknown-version.wasm" unsupported-version)
execute_process(COMMAND "${TOOL}" -g "${work}/unknown-version.wasm" -o "${work}/unknown-version.asm"
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0 OR NOT error MATCHES "\\[debug-info\\].*only DWARF v2-v4 line tables")
  message(FATAL_ERROR "unsupported DWARF is missing the fallback diagnostic:\n${error}")
endif()

# Unsupported VirconWasm operations include best-available source identity.
execute_process(COMMAND "${WASM_AS}" "${TESTS_DIR}/dwarf/unsupported.wat" --debuginfo
  -o "${work}/unsupported-plain.wasm" RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "cannot assemble unsupported DWARF fixture: ${error}")
endif()
execute_process(COMMAND "${FIXTURE_GENERATOR}" "${work}/unsupported-plain.wasm" "${work}/unsupported.wasm"
  RESULT_VARIABLE result)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "cannot append unsupported DWARF fixture sections")
endif()
execute_process(COMMAND "${TOOL}" --validate-only "${work}/unsupported.wasm" --entry main
  RESULT_VARIABLE result ERROR_VARIABLE unsupported_error)
if(result EQUAL 0)
  message(FATAL_ERROR "unsupported DWARF fixture was unexpectedly accepted")
endif()
foreach(fragment IN ITEMS "Wasm f32.sqrt" "function" "fixture.zig:37:0" "expression path")
  string(FIND "${unsupported_error}" "${fragment}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "source diagnostic is missing: ${fragment}\n${unsupported_error}")
  endif()
endforeach()

file(REMOVE_RECURSE "${work}")
