/* Command-line driver for the Wasm decoding, validation, lowering, and emit
 * pipeline. */

#include "diagnostics.h"
#include "emitter.h"
#include "legalize.h"
#include "lowering.h"
#include "validator.h"
#include "vircon_ir.h"
#include "wasm_module.h"

#include <stdio.h>
#include <string.h>

/* Prints the deliberately small public command-line interface. */
static void print_usage(FILE *stream) {
  fprintf(stream, "Usage: wasm2vircon input.wasm [--entry NAME] "
                  "[--skip-input-optimization] [--optimization-remarks] -o output.asm\n"
                  "       wasm2vircon --validate-only input.wasm [--entry NAME] "
                  "[--skip-input-optimization]\n"
                  "       wasm2vircon --report-profile input.wasm\n"
                  "\n"
                  "Translate the supported VirconWasm v1.14 profile into Vircon32 "
                  "assembly.\n"
                  "The default entry export is main; --entry selects a different "
                  "frontend\n"
                  "entry export. Entries may return void or i32.\n"
                  "\n"
                  "--validate-only performs decoding and VirconWasm validation without "
                  "writing assembly.\n"
                  "Binaryen normalization runs before compiler-owned processing and validation. "
                  "--skip-input-optimization\n"
                  "bypasses only those in-process passes for diagnostics and tests.\n"
                  "--input-optimization=cleanup|locals|loops|cse|none selects an in-process pass profile.\n"
                  "Cleanup is the default; locals, loops, and cse are opt-in evaluation profiles.\n"
                  "--optimization-remarks reports lowering decisions on stderr; assembly is unchanged.\n"
                  "--report-profile writes a Binaryen-decoded module inventory and "
                  "complete Wasm text; it\n"
                  "does not claim that the module is accepted by the restricted "
                  "VirconWasm profile. It also inventories input DWARF and reports\n"
                  "best-available function source locations. DWARF custom sections are\n"
                  "handled before Binaryen, so unstripped frontend modules are accepted.\n");
}

/* Parses one module invocation and releases every compiler stage on exit. */
int main(int argc, char **argv) {
  const char *input_path = NULL;
  const char *output_path = NULL;
  const char *entry_name = "main";
  bool skip_input_optimization = false, explicit_input_optimization = false;
  WasmInputOptimization input_optimization = WASM_INPUT_CLEANUP;
  const char *input_optimization_name = "cleanup";
  LoweringOptions lowering_options = {0};
  bool validate_only = false;
  bool report_profile = false;
  Diagnostics diagnostics;
  WasmModule module;
  ValidatedModule validated;
  VirconIrProgram program;
  int index;
  int status = 1;

  diagnostics_init(&diagnostics, stderr);
  memset(&module, 0, sizeof(module));
  memset(&validated, 0, sizeof(validated));
  vircon_ir_init(&program);

  for (index = 1; index < argc; index++) {
    if (strcmp(argv[index], "--help") == 0) {
      print_usage(stdout);
      status = 0;
      goto done;
    }
    if (strcmp(argv[index], "--entry") == 0) {
      if (++index == argc) {
        diagnostics_error(&diagnostics, "missing name after --entry");
        goto done;
      }
      entry_name = argv[index];
      continue;
    }
    if (strcmp(argv[index], "--skip-input-optimization") == 0) {
      skip_input_optimization = true;
      continue;
    }
    if (strncmp(argv[index], "--input-optimization=", 21) == 0) {
      const char *name = argv[index] + 21;
      if (strcmp(name, "none") == 0)
        input_optimization = WASM_INPUT_NONE;
      else if (strcmp(name, "cleanup") == 0)
        input_optimization = WASM_INPUT_CLEANUP;
      else if (strcmp(name, "locals") == 0)
        input_optimization = WASM_INPUT_LOCALS;
      else if (strcmp(name, "loops") == 0)
        input_optimization = WASM_INPUT_LOOPS;
      else if (strcmp(name, "cse") == 0)
        input_optimization = WASM_INPUT_CSE;
      else {
        diagnostics_error(&diagnostics, "unknown input optimization '%s'; choose none, cleanup, locals, loops, or cse",
                          name);
        goto done;
      }
      explicit_input_optimization = true;
      input_optimization_name = name;
      continue;
    }
    if (strcmp(argv[index], "--optimization-remarks") == 0) {
      lowering_options.optimization_remarks = true;
      continue;
    }
    if (strcmp(argv[index], "--validate-only") == 0) {
      validate_only = true;
      continue;
    }
    if (strcmp(argv[index], "--report-profile") == 0) {
      report_profile = true;
      continue;
    }
    if (strcmp(argv[index], "-o") == 0) {
      if (++index == argc) {
        diagnostics_error(&diagnostics, "missing path after -o");
        goto done;
      }
      output_path = argv[index];
      continue;
    }
    if (argv[index][0] == '-') {
      diagnostics_error(&diagnostics, "unknown option '%s'", argv[index]);
      goto done;
    }
    if (input_path != NULL) {
      diagnostics_error(&diagnostics, "only one input Wasm module is supported");
      goto done;
    }
    input_path = argv[index];
  }
  if (skip_input_optimization && explicit_input_optimization) {
    diagnostics_error(&diagnostics, "--skip-input-optimization and --input-optimization cannot be combined");
    goto done;
  }
  if (skip_input_optimization) {
    input_optimization = WASM_INPUT_NONE;
    input_optimization_name = "none";
  }
  if (validate_only && report_profile) {
    diagnostics_error(&diagnostics, "--validate-only and --report-profile cannot be used "
                                    "together");
    goto done;
  }
  if (input_path == NULL || ((!validate_only && !report_profile && output_path == NULL) ||
                             ((validate_only || report_profile) && output_path != NULL))) {
    print_usage(stderr);
    goto done;
  }
  if (report_profile) {
    if (!wasm_module_report_profile(input_path, stdout, &diagnostics))
      goto done;
    status = 0;
    goto done;
  }
  if (!wasm_module_load(input_path, entry_name, input_optimization, &module, &diagnostics)) {
    goto done;
  }
  if (!wasm_module_legalize_linker_artifacts(&module, &diagnostics)) {
    goto done;
  }
  if (!validate_virconwasm_v1(&module, entry_name, &validated, &diagnostics)) {
    goto done;
  }
  if (validate_only) {
    fprintf(stdout, "%s: VirconWasm v1.14 validation passed for entry '%s'\n", input_path, entry_name);
    status = 0;
    goto done;
  }
  if (lowering_options.optimization_remarks)
    diagnostics_note(&diagnostics, "optimization: input profile=%s", input_optimization_name);
  if (!lower_module_to_vircon_ir(&validated, &program, &lowering_options, &diagnostics))
    goto done;
  vircon_ir_optimize_local(&program);
  vircon_ir_forward_memory(&program);
  vircon_ir_eliminate_dead_frame_stores(&program);
  vircon_ir_allocate_scalars(&program);
  vircon_ir_optimize_local(&program);
  if (!emit_vircon_assembly(&program, output_path, &diagnostics))
    goto done;
  status = 0;

done:
  vircon_ir_dispose(&program);
  validated_module_dispose(&validated);
  wasm_module_dispose(&module);
  return status;
}
