/* Command-line driver for the Wasm decoding, validation, lowering, and emit
 * pipeline. */

#include "diagnostics.h"
#include "emitter.h"
#include "legalize.h"
#include "lowering.h"
#include "validator.h"
#include "vircon_ir.h"
#include "wasm_module.h"
#include "wasm2vircon_version.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

typedef enum StatsFormat {
  STATS_NONE,
  STATS_TEXT,
  STATS_JSON
} StatsFormat;

typedef enum OptimizationPass {
  PASS_LOOP_VERSIONING,
  PASS_LOCAL_SIMPLIFICATION,
  PASS_MEMORY_FORWARDING,
  PASS_DEAD_FRAME_STORES,
  PASS_SCALAR_ALLOCATION,
  PASS_COUNT
} OptimizationPass;

static const struct {
  const char *name;
  int minimum_level;
} optimization_passes[PASS_COUNT] = {
  [PASS_LOOP_VERSIONING] = {"loop-versioning", 2},
  [PASS_LOCAL_SIMPLIFICATION] = {"local-simplification", 1},
  [PASS_MEMORY_FORWARDING] = {"memory-forwarding", 2},
  [PASS_DEAD_FRAME_STORES] = {"dead-frame-stores", 2},
  [PASS_SCALAR_ALLOCATION] = {"scalar-allocation", 2},
};

typedef struct CompileStats {
  size_t reachable_functions;
  size_t instructions_before, instructions_after;
  size_t forwarded_loads, removed_frame_stores, allocated_operands;
  double times_ms[5];
} CompileStats;

static double cpu_time_ms(void) {
#ifdef _WIN32
  /* The Windows CRT clock measures elapsed time. Query CPU time directly. */
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    return -1;
  uint64_t kernel_ticks = ((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
  uint64_t user_ticks = ((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime;
  return ((double)kernel_ticks + (double)user_ticks) / 10000;
#else
  clock_t now = clock();
  return now == (clock_t)-1 ? -1 : (double)now * 1000 / CLOCKS_PER_SEC;
#endif
}

static size_t instruction_count(const VirconIrProgram *program) {
  size_t count = 0;
  for (size_t i = 0; i < program->count; ++i)
    if (program->nodes[i].kind == VIRCON_IR_NODE_INSTRUCTION)
      ++count;
  return count;
}

static void print_stats(StatsFormat format, const CompileStats *stats, const char *path) {
  static const char *const stages[] = {"frontend", "lowering", "optimization", "emission"};
#ifdef _WIN32
  struct _stat64 file;
  bool have_size = _stat64(path, &file) == 0;
#else
  struct stat file;
  bool have_size = stat(path, &file) == 0;
#endif
  if (format == STATS_JSON) {
    printf("{\"schema_version\":1,\"reachable_functions\":%zu,"
           "\"instructions_before\":%zu,\"instructions_after\":%zu,"
           "\"forwarded_loads\":%zu,\"removed_frame_stores\":%zu,"
           "\"allocated_frame_operands\":%zu,\"assembly_bytes\":",
           stats->reachable_functions, stats->instructions_before, stats->instructions_after,
           stats->forwarded_loads, stats->removed_frame_stores, stats->allocated_operands);
    if (have_size)
      printf("%" PRIdMAX, (intmax_t)file.st_size);
    else
      fputs("null", stdout);
    fputs(",\"cpu_ms\":{", stdout);
  } else {
    fprintf(stderr, "wasm2vircon: stats: %zu reachable functions, %zu -> %zu target instructions\n"
            "wasm2vircon: stats: %zu CFG-forwarded loads, %zu dead frame stores removed, "
            "%zu frame operands allocated to registers\n",
            stats->reachable_functions, stats->instructions_before, stats->instructions_after,
            stats->forwarded_loads, stats->removed_frame_stores, stats->allocated_operands);
    if (have_size)
      fprintf(stderr, "wasm2vircon: stats: %" PRIdMAX " assembly bytes\n", (intmax_t)file.st_size);
    else
      fputs("wasm2vircon: stats: assembly size unavailable\n", stderr);
  }
  for (size_t i = 0; i < sizeof(stages) / sizeof(*stages); ++i) {
    double start = stats->times_ms[i], end = stats->times_ms[i + 1];
    bool available = start >= 0 && end >= start;
    /* Integer milliseconds keep the JSON independent of the numeric locale. */
    uintmax_t ms = available ? (uintmax_t)(end - start) : 0;
    if (format == STATS_JSON) {
      printf("%s\"%s\":", i == 0 ? "" : ",", stages[i]);
      if (available)
        printf("%" PRIuMAX, ms);
      else
        fputs("null", stdout);
    } else if (available)
      fprintf(stderr, "wasm2vircon: stats: %s CPU time %" PRIuMAX " ms\n", stages[i], ms);
  }
  if (format == STATS_JSON)
    puts("}}");
}

/* Keep short help scannable in an ordinary 80-column terminal. */
static void print_usage(FILE *stream) {
  fprintf(stream,
          "wasm2vircon " WASM2VIRCON_VERSION " -- WebAssembly to Vircon32 assembly\n"
          "\n"
          "Usage: wasm2vircon input.wasm [options]\n"
          "       wasm2vircon --validate-only input.wasm [options]\n"
          "       wasm2vircon --report-profile input.wasm\n"
          "\n"
          "Translate the supported VirconWasm v1.14 profile. Assemble the output\n"
          "with assemble or v32as, then package it with packrom.\n"
          "\n"
          "Input and output:\n"
          "  -e, --entry NAME            Entry export (default: main; void or i32).\n"
          "  -o, --output FILE           Write assembly to FILE (default: input.asm).\n"
          "      --                     Treat remaining arguments as filenames.\n"
          "\n"
          "Inspection:\n"
          "      --validate-only        Validate without writing assembly.\n"
          "      --report-profile       Print module inventory, DWARF summary and Wasm;\n"
          "                             does not imply VirconWasm compatibility.\n"
          "\n"
          "Optimization:\n"
          "  -O0, -O1, -O2              Select backend passes (default: -O2).\n"
          "  -fPASS, -fno-PASS          Override a backend pass for any preset.\n"
          "      --list-passes          List backend passes and preset defaults.\n"
          "      --input-optimization PROFILE\n"
          "                             Binaryen passes: cleanup (default), locals,\n"
          "                             loops, cse, or none. Also accepts =PROFILE.\n"
          "      --skip-input-optimization\n"
          "                             Bypass input passes; conflicts with the above.\n"
          "      --optimization-remarks Print lowering decisions to stderr.\n"
          "\n"
          "Information:\n"
          "  -v, --verbose              Show compiler settings and stages on stderr.\n"
          "      --stats                Print translation statistics on stderr.\n"
          "      --stats=json           Write translation statistics as JSON on stdout.\n"
          "  -h, --help                 Show this help and exit.\n"
          "  -V, --version              Show the compiler version and exit.\n"
          "\n"
          "Examples:\n"
          "  wasm2vircon game.wasm -e vircon_main -o game.asm\n"
          "  wasm2vircon --validate-only game.wasm --entry=vircon_main\n"
          "  wasm2vircon game.wasm --input-optimization=cse --optimization-remarks\n"
          "\n"
          "Manual: man wasm2vircon. Full input profile: v32-wasm-reference.md.\n");
}

/* Replace only the basename's extension, retaining its input directory. */
static char *default_output_path(const char *input) {
  const char *base = input, *extension = NULL;
  for (const char *cursor = input; *cursor != '\0'; ++cursor) {
    if (*cursor == '/' || *cursor == '\\') {
      base = cursor + 1;
      extension = NULL;
    } else if (*cursor == '.' && cursor != base)
      extension = cursor;
  }
  size_t length = extension != NULL ? (size_t)(extension - input) : strlen(input);
  /* Preserve an existing .asm suffix's case so the caller can reject an
   * identical path even on case-insensitive Windows/macOS filesystems. */
  const char *suffix = ".asm";
  if (extension != NULL && strlen(extension) == 4 &&
      (extension[1] == 'a' || extension[1] == 'A') &&
      (extension[2] == 's' || extension[2] == 'S') &&
      (extension[3] == 'm' || extension[3] == 'M'))
    suffix = extension;
  char *output = malloc(length + 5);
  if (output != NULL) {
    memcpy(output, input, length);
    memcpy(output + length, suffix, 5);
  }
  return output;
}

/* Parses one module invocation and releases every compiler stage on exit. */
int main(int argc, char **argv) {
  const char *input_path = NULL;
  const char *output_path = NULL;
  char *owned_output_path = NULL;
  bool end_options = false;
  const char *entry_name = "main";
  bool skip_input_optimization = false, explicit_input_optimization = false;
  WasmInputOptimization input_optimization = WASM_INPUT_CLEANUP;
  const char *input_optimization_name = "cleanup";
  LoweringOptions lowering_options = {0};
  bool validate_only = false;
  bool report_profile = false;
  bool verbose = false;
  bool list_passes = false, backend_options_given = false;
  int optimization_level = 2;
  int pass_overrides[PASS_COUNT] = {0};
  bool passes[PASS_COUNT];
  StatsFormat stats_format = STATS_NONE;
  CompileStats stats = {0};
  Diagnostics diagnostics;
  WasmModule module;
  ValidatedModule validated;
  VirconIrProgram program;
  int index;
  int status = 2;

  diagnostics_init(&diagnostics, stderr);
  memset(&module, 0, sizeof(module));
  memset(&validated, 0, sizeof(validated));
  vircon_ir_init(&program);

  for (index = 1; index < argc; index++) {
    if (end_options || argv[index][0] != '-') {
      if (input_path != NULL) {
        diagnostics_error(&diagnostics, "only one input Wasm module is supported");
        goto done;
      }
      input_path = argv[index];
      continue;
    }
    if (strcmp(argv[index], "--") == 0) {
      end_options = true;
      continue;
    }
    if (strcmp(argv[index], "--version") == 0 || strcmp(argv[index], "-V") == 0) {
      puts("wasm2vircon " WASM2VIRCON_VERSION);
      status = 0;
      goto done;
    }
    if (strcmp(argv[index], "--help") == 0 || strcmp(argv[index], "-h") == 0) {
      print_usage(stdout);
      status = 0;
      goto done;
    }
    if (strcmp(argv[index], "--entry") == 0 || strcmp(argv[index], "-e") == 0 ||
        strncmp(argv[index], "--entry=", 8) == 0) {
      if (strncmp(argv[index], "--entry=", 8) == 0)
        entry_name = argv[index] + 8;
      else {
        if (++index == argc) {
          diagnostics_error(&diagnostics, "missing name after --entry");
          goto done;
        }
        entry_name = argv[index];
      }
      if (*entry_name == '\0') {
        diagnostics_error(&diagnostics, "--entry requires a nonempty export name");
        goto done;
      }
      continue;
    }
    if (strcmp(argv[index], "--skip-input-optimization") == 0) {
      skip_input_optimization = true;
      continue;
    }
    if (strcmp(argv[index], "--input-optimization") == 0 ||
        strncmp(argv[index], "--input-optimization=", 21) == 0) {
      const char *name;
      if (strcmp(argv[index], "--input-optimization") == 0) {
        if (++index == argc) {
          diagnostics_error(&diagnostics, "missing profile after --input-optimization");
          goto done;
        }
        name = argv[index];
      } else
        name = argv[index] + 21;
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
    if (strcmp(argv[index], "--list-passes") == 0) {
      list_passes = true;
      continue;
    }
    if (strcmp(argv[index], "-O0") == 0 || strcmp(argv[index], "-O1") == 0 ||
        strcmp(argv[index], "-O2") == 0) {
      optimization_level = argv[index][2] - '0';
      backend_options_given = true;
      continue;
    }
    if (strncmp(argv[index], "-f", 2) == 0) {
      bool disable = strncmp(argv[index], "-fno-", 5) == 0;
      const char *name = argv[index] + (disable ? 5 : 2);
      size_t pass = 0;
      while (pass < PASS_COUNT && strcmp(name, optimization_passes[pass].name) != 0)
        ++pass;
      if (pass == PASS_COUNT) {
        diagnostics_error(&diagnostics, "unknown optimization pass '%s'; see --list-passes", name);
        goto done;
      }
      pass_overrides[pass] = disable ? -1 : 1;
      backend_options_given = true;
      continue;
    }
    if (strcmp(argv[index], "-v") == 0 || strcmp(argv[index], "--verbose") == 0) {
      verbose = true;
      continue;
    }
    if (strcmp(argv[index], "--stats") == 0 || strcmp(argv[index], "--stats=json") == 0) {
      stats_format = strcmp(argv[index], "--stats") == 0 ? STATS_TEXT : STATS_JSON;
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
    if (strcmp(argv[index], "-o") == 0 || strcmp(argv[index], "--output") == 0 ||
        strncmp(argv[index], "--output=", 9) == 0 || strncmp(argv[index], "-o", 2) == 0) {
      if (strncmp(argv[index], "--output=", 9) == 0)
        output_path = argv[index] + 9;
      else if (strncmp(argv[index], "-o", 2) == 0 && argv[index][2] != '\0')
        output_path = argv[index] + 2;
      else {
        if (++index == argc) {
          diagnostics_error(&diagnostics, "missing path after --output (-o)");
          goto done;
        }
        output_path = argv[index];
      }
      if (*output_path == '\0') {
        diagnostics_error(&diagnostics, "--output requires a nonempty path");
        goto done;
      }
      continue;
    }
    diagnostics_error(&diagnostics, "unknown option '%s'", argv[index]);
    goto done;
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
  for (size_t pass = 0; pass < PASS_COUNT; ++pass)
    passes[pass] = pass_overrides[pass] == 0
        ? optimization_level >= optimization_passes[pass].minimum_level
        : pass_overrides[pass] > 0;
  if (list_passes) {
    puts("Backend pass             Enabled from  Selected");
    for (size_t pass = 0; pass < PASS_COUNT; ++pass)
      printf("%-24s -O%d           %s\n", optimization_passes[pass].name,
             optimization_passes[pass].minimum_level, passes[pass] ? "on" : "off");
    status = 0;
    goto done;
  }
  if (input_path == NULL) {
    diagnostics_error(&diagnostics, "an input Wasm module is required");
    goto done;
  }
  if ((validate_only || report_profile) && output_path != NULL) {
    diagnostics_error(&diagnostics, "--output cannot be combined with --validate-only or --report-profile");
    goto done;
  }
  if ((validate_only || report_profile) && stats_format != STATS_NONE) {
    diagnostics_error(&diagnostics, "--stats requires translation mode");
    goto done;
  }
  if ((validate_only || report_profile) && backend_options_given) {
    diagnostics_error(&diagnostics, "backend optimization options require translation mode");
    goto done;
  }
  if (!validate_only && !report_profile && output_path == NULL) {
    owned_output_path = default_output_path(input_path);
    if (owned_output_path == NULL) {
      diagnostics_error(&diagnostics, "out of memory deriving output path");
      status = 1;
      goto done;
    }
    output_path = owned_output_path;
    if (strcmp(output_path, input_path) == 0) {
      diagnostics_error(&diagnostics, "default output would overwrite the input; choose a different --output path");
      goto done;
    }
  }
  status = 1;
  if (report_profile) {
    if (verbose)
      diagnostics_note(&diagnostics, "reporting input profile for '%s'", input_path);
    if (!wasm_module_report_profile(input_path, stdout, &diagnostics))
      goto done;
    status = 0;
    goto done;
  }
  if (verbose)
    diagnostics_note(&diagnostics, "%s '%s' with entry '%s' and input optimization profile '%s'",
                     validate_only ? "validating" : "translating", input_path, entry_name, input_optimization_name);
  if (stats_format != STATS_NONE)
    stats.times_ms[0] = cpu_time_ms();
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
  if (stats_format != STATS_NONE) {
    stats.times_ms[1] = cpu_time_ms();
    for (size_t i = 0; i < module.function_count; ++i)
      if (validated.reachable[i] && !module.functions[i].is_import)
        ++stats.reachable_functions;
  }
  if (lowering_options.optimization_remarks)
    diagnostics_note(&diagnostics, "optimization: input profile=%s", input_optimization_name);
  lowering_options.disable_loop_versioning = !passes[PASS_LOOP_VERSIONING];
  if (verbose) {
    diagnostics_note(&diagnostics, "backend passes: -O%d with the following settings", optimization_level);
    for (size_t pass = 0; pass < PASS_COUNT; ++pass)
      diagnostics_note(&diagnostics, "  %s: %s", optimization_passes[pass].name, passes[pass] ? "on" : "off");
  }
  if (!lower_module_to_vircon_ir(&validated, &program, &lowering_options, &diagnostics))
    goto done;
  if (stats_format != STATS_NONE) {
    stats.times_ms[2] = cpu_time_ms();
    stats.instructions_before = instruction_count(&program);
  }
  if (passes[PASS_LOCAL_SIMPLIFICATION])
    vircon_ir_optimize_local(&program);
  if (passes[PASS_MEMORY_FORWARDING])
    stats.forwarded_loads = vircon_ir_forward_memory(&program);
  if (passes[PASS_DEAD_FRAME_STORES]) {
    size_t before = program.count;
    vircon_ir_eliminate_dead_frame_stores(&program);
    stats.removed_frame_stores = before - program.count;
  }
  if (passes[PASS_SCALAR_ALLOCATION])
    stats.allocated_operands = vircon_ir_allocate_scalars(&program);
  if (passes[PASS_LOCAL_SIMPLIFICATION])
    vircon_ir_optimize_local(&program);
  if (stats_format != STATS_NONE) {
    stats.times_ms[3] = cpu_time_ms();
    stats.instructions_after = instruction_count(&program);
  }
  if (verbose)
    diagnostics_note(&diagnostics, "writing assembly to '%s'", output_path);
  if (!emit_vircon_assembly(&program, output_path, &diagnostics))
    goto done;
  if (stats_format != STATS_NONE) {
    stats.times_ms[4] = cpu_time_ms();
    print_stats(stats_format, &stats, output_path);
  }
  status = 0;

done:
  if (status == 2)
    fputs("Try 'wasm2vircon --help' for usage.\n", stderr);
  free(owned_output_path);
  vircon_ir_dispose(&program);
  validated_module_dispose(&validated);
  wasm_module_dispose(&module);
  return status;
}
