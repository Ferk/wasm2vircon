/* VirconWasm policy validator and platform-import registry. */

#include "validator.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "target_layout.h"

/* Exact signature accepted for one language-neutral platform import. */
typedef struct ImportSpec {
  const char *module, *name;
  WasmValueType params[4];
  size_t param_count;
  WasmValueType result;
} ImportSpec;

/* Returns whether a function name carries more information than its index. */
static bool has_descriptive_function_name(const char *name) {
  const unsigned char *cursor = (const unsigned char *)name;
  if (name == NULL || name[0] == '\0')
    return false;
  while (*cursor != '\0') {
    if (!isdigit(*cursor))
      return true;
    ++cursor;
  }
  return false;
}

/* Reports a validation failure at a compiler-owned Wasm expression. */
static void validation_expression_error(Diagnostics *diagnostics, const WasmFunction *function,
                                        const WasmExpr *expression, const char *format, ...) {
  char reason[512];
  va_list arguments;
  const char *name = function->diagnostic_name;
  va_start(arguments, format);
  vsnprintf(reason, sizeof(reason), format, arguments);
  va_end(arguments);
  if (has_descriptive_function_name(name)) {
    if (function->source_file != NULL)
      diagnostics_error(diagnostics,
                        "Wasm %s in function %zu '%s' at %s:%u:%u, expression path %s: %s", expression->opcode,
                        function->index, name, function->source_file, function->source_line, function->source_column,
                        expression->path, reason);
    else
      diagnostics_error(diagnostics, "Wasm %s in function %zu '%s' at expression path %s: %s", expression->opcode,
                        function->index, name, expression->path, reason);
  } else if (function->source_file != NULL)
    diagnostics_error(diagnostics, "Wasm %s in function %zu at %s:%u:%u, expression path %s: %s",
                      expression->opcode, function->index, function->source_file, function->source_line,
                      function->source_column, expression->path, reason);
  else
    diagnostics_error(diagnostics, "Wasm %s in function %zu at expression path %s: %s", expression->opcode,
                      function->index, expression->path, reason);
}

/* Reports a function-level validation failure when no expression is available.
 */
static void validation_function_error(Diagnostics *diagnostics, const WasmFunction *function, const char *format, ...) {
  char reason[512];
  va_list arguments;
  const char *name = function->diagnostic_name;
  va_start(arguments, format);
  vsnprintf(reason, sizeof(reason), format, arguments);
  va_end(arguments);
  if (has_descriptive_function_name(name)) {
    if (function->source_file != NULL)
      diagnostics_error(diagnostics, "function %zu '%s' at %s:%u:%u: %s", function->index, name,
                        function->source_file, function->source_line, function->source_column, reason);
    else
      diagnostics_error(diagnostics, "function %zu '%s': %s", function->index, name, reason);
  } else if (function->source_file != NULL)
    diagnostics_error(diagnostics, "function %zu at %s:%u:%u: %s", function->index, function->source_file,
                      function->source_line, function->source_column, reason);
  else
    diagnostics_error(diagnostics, "function %zu: %s", function->index, reason);
}

static const ImportSpec IMPORTS[] = {
    {"env", "vircon_set_background_color", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_end_frame", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_gpu_get_selected_texture", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_get_remaining_pixels", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_select_texture", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_gpu_get_selected_region", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_get_region_min_x", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_get_region_min_y", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_select_region", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_gpu_set_drawing_point", {WASM_VALUE_I32, WASM_VALUE_I32}, 2, WASM_VALUE_NONE},
    {"env", "vircon_gpu_draw_region", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_gpu_set_region_minimum", {WASM_VALUE_I32, WASM_VALUE_I32}, 2, WASM_VALUE_NONE},
    {"env", "vircon_gpu_set_region_maximum", {WASM_VALUE_I32, WASM_VALUE_I32}, 2, WASM_VALUE_NONE},
    {"env", "vircon_gpu_set_region_hotspot", {WASM_VALUE_I32, WASM_VALUE_I32}, 2, WASM_VALUE_NONE},
    {"env", "vircon_spu_select_channel", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_select_sound", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_get_selected_sound", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_spu_get_selected_channel", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_spu_set_sound_play_with_loop", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_set_sound_loop_start", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_set_sound_loop_end", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_set_channel_assigned_sound", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_play_selected_channel", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_spu_pause_selected_channel", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_spu_stop_selected_channel", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_spu_set_channel_volume", {WASM_VALUE_F32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_set_channel_loop_enabled", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_set_global_volume", {WASM_VALUE_F32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_spu_set_channel_position", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_gpu_set_multiply_color", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_gpu_get_multiply_color", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_set_active_blending", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_gpu_get_active_blending", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_get_drawing_point_x", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_get_drawing_point_y", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_gpu_set_drawing_scale_bits", {WASM_VALUE_I32, WASM_VALUE_I32}, 2, WASM_VALUE_NONE},
    {"env", "vircon_gpu_set_drawing_scale", {WASM_VALUE_F32, WASM_VALUE_F32}, 2, WASM_VALUE_NONE},
    {"env", "vircon_gpu_get_drawing_scale_x", {WASM_VALUE_NONE}, 0, WASM_VALUE_F32},
    {"env", "vircon_gpu_get_drawing_scale_y", {WASM_VALUE_NONE}, 0, WASM_VALUE_F32},
    {"env", "vircon_gpu_draw_region_zoomed", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_gpu_set_drawing_angle", {WASM_VALUE_F32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_gpu_get_drawing_angle", {WASM_VALUE_NONE}, 0, WASM_VALUE_F32},
    {"env", "vircon_gpu_draw_region_rotated", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_gpu_draw_region_rotozoomed", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_cpu_sin", {WASM_VALUE_F32}, 1, WASM_VALUE_F32},
    {"env", "vircon_cpu_acos", {WASM_VALUE_F32}, 1, WASM_VALUE_F32},
    {"env", "vircon_cpu_log", {WASM_VALUE_F32}, 1, WASM_VALUE_F32},
    {"env", "vircon_cpu_pow", {WASM_VALUE_F32, WASM_VALUE_F32}, 2, WASM_VALUE_F32},
    {"env", "vircon_cpu_fmod", {WASM_VALUE_F32, WASM_VALUE_F32}, 2, WASM_VALUE_F32},
    {"env", "vircon_cpu_imin", {WASM_VALUE_I32, WASM_VALUE_I32}, 2, WASM_VALUE_I32},
    {"env", "vircon_cpu_imax", {WASM_VALUE_I32, WASM_VALUE_I32}, 2, WASM_VALUE_I32},
    {"env", "vircon_cpu_iabs", {WASM_VALUE_I32}, 1, WASM_VALUE_I32},
    {"env", "vircon_cpu_fmin", {WASM_VALUE_F32, WASM_VALUE_F32}, 2, WASM_VALUE_F32},
    {"env", "vircon_cpu_fmax", {WASM_VALUE_F32, WASM_VALUE_F32}, 2, WASM_VALUE_F32},
    {"env", "vircon_cpu_fabs", {WASM_VALUE_F32}, 1, WASM_VALUE_F32},
    {"env", "vircon_cpu_floor", {WASM_VALUE_F32}, 1, WASM_VALUE_F32},
    {"env", "vircon_cpu_ceil", {WASM_VALUE_F32}, 1, WASM_VALUE_F32},
    {"env", "vircon_cpu_round", {WASM_VALUE_F32}, 1, WASM_VALUE_F32},
    {"env", "vircon_cpu_atan2", {WASM_VALUE_F32, WASM_VALUE_F32}, 2, WASM_VALUE_F32},
    {"env", "vircon_cpu_halt", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_input_select_gamepad", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_input_get_selected_gamepad", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_left", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_right", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_up", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_down", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_connected", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_button_a", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_button_b", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_button_x", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_button_y", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_button_l", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_button_r", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_input_gamepad_button_start", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_timer_get_frame_counter", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_timer_get_cycle_counter", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_timer_get_current_time", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_timer_get_current_date", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_rng_get_current_value", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_rng_set_current_value", {WASM_VALUE_I32}, 1, WASM_VALUE_NONE},
    {"env", "vircon_memcard_is_connected", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_memcard_read_word", {WASM_VALUE_I32}, 1, WASM_VALUE_I32},
    {"env", "vircon_memcard_write_word", {WASM_VALUE_I32, WASM_VALUE_I32}, 2, WASM_VALUE_NONE},
    {"env", "vircon_ram_read_word", {WASM_VALUE_I32}, 1, WASM_VALUE_I32},
    {"env", "vircon_spu_get_channel_state", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_spu_get_channel_speed", {WASM_VALUE_NONE}, 0, WASM_VALUE_F32},
    {"env", "vircon_spu_get_channel_position", {WASM_VALUE_NONE}, 0, WASM_VALUE_I32},
    {"env", "vircon_spu_get_global_volume", {WASM_VALUE_NONE}, 0, WASM_VALUE_F32},
    {"env", "vircon_spu_pause_all_channels", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_spu_stop_all_channels", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_spu_resume_all_channels", {WASM_VALUE_NONE}, 0, WASM_VALUE_NONE},
    {"env", "vircon_spu_set_channel_speed", {WASM_VALUE_F32}, 1, WASM_VALUE_NONE},
};

/* Effects are intentionally separate from signatures. Any import absent from
 * this list is a linear-memory clobber, even if it is accepted by IMPORTS. */
typedef struct ImportMemoryEffect {
  const char *module, *name;
  bool preserves_linear_memory;
} ImportMemoryEffect;

static const ImportMemoryEffect IMPORT_MEMORY_EFFECTS[] = {
    {"env", "vircon_cpu_atan2", true},
    {"env", "vircon_gpu_set_drawing_angle", true},
    {"env", "vircon_gpu_set_multiply_color", true},
    {"env", "vircon_gpu_set_drawing_point", true},
    {"env", "vircon_gpu_draw_region", true},
    {"env", "vircon_gpu_draw_region_zoomed", true},
    {"env", "vircon_gpu_draw_region_rotated", true},
    {"env", "vircon_gpu_draw_region_rotozoomed", true},
};

/* Finds the accepted platform-import definition for a module/name pair. */
static const ImportSpec *find_import_spec(const char *module, const char *name) {
  size_t index;
  for (index = 0; index < sizeof(IMPORTS) / sizeof(IMPORTS[0]); ++index)
    if (strcmp(module, IMPORTS[index].module) == 0 && strcmp(name, IMPORTS[index].name) == 0)
      return &IMPORTS[index];
  return NULL;
}

/* Exposes only audited import memory effects to frontend optimizations.
 * The whitelist is intentionally separate from signature validation: adding
 * an import to IMPORTS must not silently make it a load-cache exception. */
bool platform_import_preserves_linear_memory(const WasmFunction *function) {
  size_t index;
  if (function == NULL || !function->is_import)
    return false;
  for (index = 0; index < sizeof(IMPORT_MEMORY_EFFECTS) / sizeof(IMPORT_MEMORY_EFFECTS[0]); ++index) {
    const ImportMemoryEffect *effect = &IMPORT_MEMORY_EFFECTS[index];
    if (strcmp(function->import_module, effect->module) == 0 &&
        strcmp(function->import_name, effect->name) == 0)
      return effect->preserves_linear_memory;
  }
  return false;
}

/* Checks an imported function against its exact profile signature. */
static bool matches_signature(const WasmFunction *function, const ImportSpec *spec) {
  size_t index;
  if (function->param_count != spec->param_count || function->result != spec->result)
    return false;
  for (index = 0; index < spec->param_count; ++index)
    if (function->params[index] != spec->params[index])
      return false;
  return true;
}

/* Checks one statically resolved table target against a call_indirect site's
 * exact Wasm function type. A mismatch is a runtime trap for that slot. */
static bool matches_indirect_signature(const WasmFunction *function, const WasmExpr *call) {
  size_t index;
  if (function->param_count != call->signature_param_count || function->result != call->signature_result)
    return false;
  for (index = 0; index < function->param_count; ++index)
    if (function->params[index] != call->signature_params[index])
      return false;
  return true;
}

/* Checks the profile's supported parameter, local, and result types. */
static bool function_has_supported_signature(const WasmFunction *function) {
  size_t index;
  if (function->result != WASM_VALUE_NONE && function->result != WASM_VALUE_I32 &&
      function->result != WASM_VALUE_F32 && function->result != WASM_VALUE_I64)
    return false;
  for (index = 0; index < function->param_count; ++index)
    if (function->params[index] != WASM_VALUE_I32 && function->params[index] != WASM_VALUE_F32 &&
        function->params[index] != WASM_VALUE_I64)
      return false;
  for (index = 0; index < function->local_count; ++index)
    if (function->locals[index] != WASM_VALUE_I32 && function->locals[index] != WASM_VALUE_F32 &&
        function->locals[index] != WASM_VALUE_I64)
      return false;
  return true;
}

/* Returns a declared local type, including parameters in the Wasm index space.
 */
static WasmValueType local_type(const WasmFunction *function, uint32_t index) {
  if (index < function->param_count)
    return function->params[index];
  index -= (uint32_t)function->param_count;
  return index < function->local_count ? function->locals[index] : WASM_VALUE_OTHER;
}

/* Returns the stable decoded index stored with a Wasm function. */
static size_t function_index(const WasmModule *module, const WasmFunction *function) {
  (void)module;
  return function->index;
}

static bool validate_function(const WasmModule *module, const WasmFunction *function, bool *reachable,
                              Diagnostics *diagnostics);

/* Recursively validates supported expressions and records direct-call
 * reachability. */
static bool validate_expression(const WasmModule *module, const WasmFunction *function, const WasmExpr *expression,
                                bool *reachable, Diagnostics *diagnostics) {
  const WasmFunction *callee;
  const ImportSpec *spec;
  size_t index;
  switch (expression->kind) {
  case WASM_EXPR_NOP:
    return true;
  case WASM_EXPR_BLOCK:
    for (index = 0; index < expression->child_count; ++index)
      if (!validate_expression(module, function, expression->children[index], reachable, diagnostics))
        return false;
    return true;
  case WASM_EXPR_LOOP:
    for (index = 0; index < expression->child_count; ++index)
      if (!validate_expression(module, function, expression->children[index], reachable, diagnostics))
        return false;
    return true;
  case WASM_EXPR_BR:
    return expression->child_count == 0 ||
           (expression->child_count == 1 &&
            validate_expression(module, function, expression->children[0], reachable, diagnostics));
  case WASM_EXPR_UNREACHABLE:
  case WASM_EXPR_I32_CONST:
  case WASM_EXPR_I64_CONST:
  case WASM_EXPR_F32_CONST:
    return true;
  case WASM_EXPR_BR_IF:
    if (expression->child_count != 1 && expression->child_count != 2) {
      validation_expression_error(diagnostics, function, expression, "malformed br_if expression");
      return false;
    }
    for (index = 0; index < expression->child_count; ++index)
      if (!validate_expression(module, function, expression->children[index], reachable, diagnostics))
        return false;
    return true;
  case WASM_EXPR_BR_TABLE:
    if (expression->child_count != 1 || expression->name == NULL) {
      validation_expression_error(diagnostics, function, expression, "malformed br_table expression");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_IF:
    if (expression->child_count != 2 && expression->child_count != 3) {
      validation_expression_error(diagnostics, function, expression, "malformed if expression");
      return false;
    }
    if (expression->value_type != WASM_VALUE_NONE && expression->value_type != WASM_VALUE_I32 &&
        expression->value_type != WASM_VALUE_F32) {
      validation_expression_error(diagnostics, function, expression, "unsupported if result type");
      return false;
    }
    if (expression->value_type != WASM_VALUE_NONE && expression->child_count != 3) {
      validation_expression_error(diagnostics, function, expression, "value-producing if requires an else arm");
      return false;
    }
    for (index = 0; index < expression->child_count; ++index)
      if (!validate_expression(module, function, expression->children[index], reachable, diagnostics))
        return false;
    return true;
  case WASM_EXPR_LOCAL_GET:
    if (expression->index >= function->param_count + function->local_count) {
      validation_expression_error(diagnostics, function, expression, "invalid local index %u", expression->index);
      return false;
    }
    return true;
  case WASM_EXPR_LOCAL_SET:
    if (expression->index >= function->param_count + function->local_count) {
      validation_expression_error(diagnostics, function, expression, "invalid local index %u", expression->index);
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_STACK_POINTER_GET:
    return true;
  case WASM_EXPR_STACK_POINTER_SET:
    return expression->child_count == 1 &&
           validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_GLOBAL_GET:
  case WASM_EXPR_GLOBAL_SET: {
    const WasmGlobal *global = wasm_module_find_global(module, expression->name);
    if (global == NULL || global->is_stack_pointer) {
      validation_expression_error(diagnostics, function, expression, "unknown or invalid global '%s'", expression->name);
      return false;
    }
    if (expression->kind == WASM_EXPR_GLOBAL_SET &&
        (!global->is_mutable || expression->child_count != 1)) {
      validation_expression_error(diagnostics, function, expression, "global '%s' cannot be assigned", expression->name);
      return false;
    }
    if (expression->kind == WASM_EXPR_GLOBAL_GET && expression->child_count != 0) {
      validation_expression_error(diagnostics, function, expression, "malformed global.get '%s'", expression->name);
      return false;
    }
    return expression->kind == WASM_EXPR_GLOBAL_GET ||
           validate_expression(module, function, expression->children[0], reachable, diagnostics);
  }
  case WASM_EXPR_DROP:
    return expression->child_count == 1 &&
           validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_LOAD:
    if (!(((expression->bytes == 1 || expression->bytes == 2) && expression->value_type == WASM_VALUE_I32) ||
          (expression->bytes == 4 &&
           (expression->value_type == WASM_VALUE_I32 || expression->value_type == WASM_VALUE_F32)) ||
          ((expression->bytes == 1 || expression->bytes == 2 || expression->bytes == 4 || expression->bytes == 8) &&
           expression->value_type == WASM_VALUE_I64))) {
      validation_expression_error(diagnostics, function, expression,
                                  "unsupported load width, sign, or result "
                                  "type");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_STORE:
    if (!(((expression->bytes == 1 || expression->bytes == 2) && expression->value_type == WASM_VALUE_I32) ||
          (expression->bytes == 4 &&
           (expression->value_type == WASM_VALUE_I32 || expression->value_type == WASM_VALUE_F32)) ||
          ((expression->bytes == 1 || expression->bytes == 2 || expression->bytes == 4 || expression->bytes == 8) &&
           expression->value_type == WASM_VALUE_I64))) {
      validation_expression_error(diagnostics, function, expression, "unsupported store width or value type");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[1], reachable, diagnostics);
  case WASM_EXPR_I64_CONST_STORE: {
    uint64_t address;
    if (expression->child_count != 1 || expression->children[0]->kind != WASM_EXPR_I32_CONST) {
      validation_expression_error(diagnostics, function, expression, "address must be a constant i32 address");
      return false;
    }
    address = (uint64_t)(uint32_t)expression->children[0]->i32_value + expression->offset;
    if (expression->align < 4 || (address & 3u) != 0 || address + 8 > (uint64_t)module->memory_initial_pages * 65536u) {
      validation_expression_error(diagnostics, function, expression,
                                  "must be 4-byte aligned and wholly in declared linear memory");
      return false;
    }
    return true;
  }
  case WASM_EXPR_I64_LOAD_STORE:
    if (expression->child_count != 2) {
      validation_expression_error(diagnostics, function, expression, "malformed i64 aggregate transfer");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[1], reachable, diagnostics);
  case WASM_EXPR_I64_WORD_EXTRACT:
    if (expression->child_count != 1 || expression->i64_value > 63) {
      validation_expression_error(diagnostics, function, expression, "malformed i64 word extraction");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_I64_LOAD_STORE_LOCAL_TEE:
    if (expression->child_count != 2 || local_type(function, expression->index) != WASM_VALUE_I64) {
      validation_expression_error(diagnostics, function, expression, "malformed i64 aggregate local transfer");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[1], reachable, diagnostics);
  case WASM_EXPR_I64_LOCAL_WORD_EXTRACT:
    if (expression->child_count != 0 || expression->i64_value > 63 ||
        local_type(function, expression->index) != WASM_VALUE_I64) {
      validation_expression_error(diagnostics, function, expression, "malformed i64 local word extraction");
      return false;
    }
    return true;
  case WASM_EXPR_I64_LOCAL_TEE_WORD_EXTRACT:
    if (expression->child_count != 1 || expression->i64_value > 63 ||
        local_type(function, expression->index) != WASM_VALUE_I64) {
      validation_expression_error(diagnostics, function, expression, "malformed i64 aggregate local extraction");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_I64_PACKED_I32_STORE:
    if (expression->child_count != 3) {
      validation_expression_error(diagnostics, function, expression, "malformed packed i64 aggregate store");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[1], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[2], reachable, diagnostics);
  case WASM_EXPR_MEMORY_COPY:
  case WASM_EXPR_MEMORY_FILL:
    if (expression->child_count != 3) {
      validation_expression_error(diagnostics, function, expression, "malformed bulk-memory operands");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[1], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[2], reachable, diagnostics);
  case WASM_EXPR_MEMORY_SIZE:
    if (expression->child_count != 0) {
      validation_expression_error(diagnostics, function, expression, "malformed memory.size");
      return false;
    }
    return true;
  case WASM_EXPR_MEMORY_GROW:
    if (expression->child_count != 1) {
      validation_expression_error(diagnostics, function, expression, "malformed memory.grow");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_BINARY:
    if (expression->binary_op == WASM_BINARY_OTHER) {
      validation_expression_error(diagnostics, function, expression, "unsupported binary operation");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[1], reachable, diagnostics);
  case WASM_EXPR_UNARY:
    if (expression->unary_op == WASM_UNARY_OTHER) {
      validation_expression_error(diagnostics, function, expression, "unsupported unary operation");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_SELECT:
    if (expression->child_count != 3) {
      validation_expression_error(diagnostics, function, expression, "malformed select");
      return false;
    }
    return validate_expression(module, function, expression->children[0], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[1], reachable, diagnostics) &&
           validate_expression(module, function, expression->children[2], reachable, diagnostics);
  case WASM_EXPR_RETURN:
    if ((function->result == WASM_VALUE_NONE && expression->child_count != 0) ||
        ((function->result == WASM_VALUE_I32 || function->result == WASM_VALUE_F32 ||
          function->result == WASM_VALUE_I64) && expression->child_count != 1)) {
      validation_expression_error(diagnostics, function, expression, "incompatible return");
      return false;
    }
    return expression->child_count == 0 ||
           validate_expression(module, function, expression->children[0], reachable, diagnostics);
  case WASM_EXPR_CALL:
    callee = wasm_module_find_function(module, expression->name);
    if (callee == NULL) {
      validation_expression_error(diagnostics, function, expression, "target '%s' does not name a module function",
                                  expression->name);
      return false;
    }
    if (expression->child_count != callee->param_count) {
      validation_expression_error(diagnostics, function, expression, "target '%s' has %zu operands; expected %zu",
                                  expression->name, expression->child_count, callee->param_count);
      return false;
    }
    for (index = 0; index < expression->child_count; ++index)
      if (!validate_expression(module, function, expression->children[index], reachable, diagnostics))
        return false;
    if (callee->is_import) {
      spec = find_import_spec(callee->import_module, callee->import_name);
      if (spec == NULL) {
        validation_expression_error(diagnostics, function, expression, "uses unsupported import '%s.%s'",
                                    callee->import_module, callee->import_name);
        return false;
      }
      if (!matches_signature(callee, spec)) {
        validation_expression_error(diagnostics, function, expression, "import '%s.%s' has an unsupported signature",
                                    callee->import_module, callee->import_name);
        return false;
      }
      return true;
    }
    return validate_function(module, callee, reachable, diagnostics);
  case WASM_EXPR_CALL_INDIRECT: {
    const WasmTable *table = wasm_module_find_table(module, expression->name);
    if (table == NULL) {
      validation_expression_error(diagnostics, function, expression, "table '%s' is not declared",
                                  expression->name == NULL ? "" : expression->name);
      return false;
    }
    if (expression->child_count != expression->signature_param_count + 1) {
      validation_expression_error(diagnostics, function, expression, "malformed indirect-call operands");
      return false;
    }
    if (expression->signature_result != WASM_VALUE_NONE && expression->signature_result != WASM_VALUE_I32 &&
        expression->signature_result != WASM_VALUE_F32 && expression->signature_result != WASM_VALUE_I64) {
      validation_expression_error(diagnostics, function, expression, "unsupported indirect-call result type");
      return false;
    }
    for (index = 0; index < expression->signature_param_count; ++index)
      if (expression->signature_params[index] != WASM_VALUE_I32 &&
          expression->signature_params[index] != WASM_VALUE_F32 &&
          expression->signature_params[index] != WASM_VALUE_I64) {
        validation_expression_error(diagnostics, function, expression,
                                    "indirect-call parameters must use supported scalar types");
        return false;
      }
    for (index = 0; index < expression->child_count; ++index)
      if (!validate_expression(module, function, expression->children[index], reachable, diagnostics))
        return false;
    for (index = 0; index < table->initial; ++index) {
      if (table->slots[index] == NULL)
        continue;
      callee = wasm_module_find_function(module, table->slots[index]);
      if (callee == NULL) {
        validation_expression_error(diagnostics, function, expression,
                                    "table slot %zu names unknown function '%s'", index, table->slots[index]);
        return false;
      }
      /* Null and mismatched slots trap if selected, as required by Wasm. They
       * are deliberately not marked reachable from this typed call site. */
      if (!matches_indirect_signature(callee, expression))
        continue;
      if (callee->is_import) {
        validation_expression_error(diagnostics, function, expression,
                                    "matching table slot %zu targets an import; indirect platform calls are unsupported",
                                    index);
        return false;
      }
      if (!validate_function(module, callee, reachable, diagnostics))
        return false;
    }
    return true;
  }
  }
  validation_expression_error(diagnostics, function, expression, "unknown compiler-owned expression");
  return false;
}

/* Validates one defined function's signature and body. */
static bool validate_function(const WasmModule *module, const WasmFunction *function, bool *reachable,
                              Diagnostics *diagnostics) {
  size_t index = function_index(module, function);
  if (reachable[index])
    return true;
  reachable[index] = true;
  if (!function_has_supported_signature(function)) {
    validation_function_error(diagnostics, function, "reachable function has unsupported VirconWasm value types");
    return false;
  }
  return validate_expression(module, function, function->body, reachable, diagnostics);
}

/* Validates module-level policy, exports, imports, and reachable functions. */
bool validate_virconwasm_v1(const WasmModule *module, const char *entry_name, ValidatedModule *validated,
                            Diagnostics *diagnostics) {
  const WasmExport *entry_export = NULL;
  const WasmFunction *entry;
  size_t index;
  uint64_t memory_bytes, available_bytes;
  memset(validated, 0, sizeof(*validated));
  if (module->memory_count != 1 || !module->has_memory) {
    diagnostics_error(diagnostics, "VirconWasm v1 requires exactly one defined linear memory");
    return false;
  }
  if (module->has_imported_memory || module->memory_is_shared || module->memory_is_64) {
    diagnostics_error(diagnostics, "memory imports, shared memory, and memory64 are unsupported");
    return false;
  }
  if (module->table_count > 1 || (module->table_count == 0 && module->element_segment_count != 0)) {
    diagnostics_error(diagnostics, "VirconWasm supports at most one statically initialized function table");
    return false;
  }
  if (module->table_count == 1) {
    const WasmTable *table = &module->tables[0];
    if (!module->table_initialization_supported) {
      diagnostics_error(diagnostics, "unsupported function-table initialization: %s",
                        module->table_initialization_error != NULL ? module->table_initialization_error
                                                                   : "unknown table form");
      return false;
    }
    if (table->is_imported || !table->is_funcref) {
      diagnostics_error(diagnostics, "only one defined funcref table is supported");
      return false;
    }
  }
  memory_bytes = (uint64_t)module->memory_initial_pages * 65536u;
  available_bytes = VIRCON_LINEAR_MEMORY_BYTES;
  if (memory_bytes == 0 || memory_bytes > available_bytes || memory_bytes > UINT32_MAX) {
    diagnostics_error(diagnostics, "declared Wasm memory does not fit the "
                                   "reserved Vircon32 linear-memory region");
    return false;
  }
  if (module->memory_has_max && module->memory_max_pages < module->memory_initial_pages) {
    diagnostics_error(diagnostics, "declared Wasm memory maximum is invalid");
    return false;
  }
  if (module->has_stack_pointer_global) {
    if (!module->stack_pointer_global_is_valid) {
      diagnostics_error(diagnostics, "__stack_pointer must be a defined mutable i32 global with an i32.const initializer");
      return false;
    }
    if ((uint64_t)module->stack_pointer_initial > memory_bytes || (module->stack_pointer_initial & 3u) != 0) {
      diagnostics_error(diagnostics, "__stack_pointer initializer must be a 4-byte-aligned "
                                     "byte offset within declared linear memory");
      return false;
    }
  }
  {
    size_t mutable_count = 0;
    for (index = 0; index < module->global_count; ++index) {
      const WasmGlobal *global = &module->globals[index];
      if (global->is_stack_pointer)
        continue;
      if (global->import_module[0] != '\0') {
        diagnostics_error(diagnostics, "imported Wasm global '%s' is unsupported", global->name);
        return false;
      }
      if ((global->type != WASM_VALUE_I32 && global->type != WASM_VALUE_F32) || !global->initializer_is_const) {
        diagnostics_error(diagnostics, "global '%s' requires a constant i32 or f32 initializer", global->name);
        return false;
      }
      if (global->is_mutable)
        ++mutable_count;
    }
    if (mutable_count > VIRCON_WASM_GLOBAL_WORD_CAPACITY) {
      diagnostics_error(diagnostics, "%zu mutable Wasm globals exceed the available compiler-owned RAM words",
                        mutable_count);
      return false;
    }
  }
  for (index = 0; index < module->data_segment_count; ++index) {
    const WasmDataSegment *segment = &module->data_segments[index];
    if (segment->is_passive || !segment->offset_is_i32_const ||
        (uint64_t)segment->offset + segment->size > memory_bytes) {
      diagnostics_error(diagnostics, "data segment %zu is not an in-bounds active constant-offset segment", index);
      return false;
    }
  }
  for (index = 0; index < module->function_count; ++index) {
    const WasmFunction *function = &module->functions[index];
    const ImportSpec *spec;
    if (!function->is_import)
      continue;
    spec = find_import_spec(function->import_module, function->import_name);
    if (spec == NULL) {
      validation_function_error(diagnostics, function, "unsupported import '%s.%s'", function->import_module,
                                function->import_name);
      return false;
    }
    if (!matches_signature(function, spec)) {
      validation_function_error(diagnostics, function, "import '%s.%s' has an unsupported signature",
                                function->import_module, function->import_name);
      return false;
    }
  }
  for (index = 0; index < module->export_count; ++index)
    if (module->exports[index].is_table) {
      diagnostics_error(diagnostics, "exported function tables are unsupported");
      return false;
    }
  for (index = 0; index < module->export_count; ++index)
    if (strcmp(module->exports[index].name, entry_name) == 0) {
      entry_export = &module->exports[index];
      break;
    }
  if (entry_export == NULL || !entry_export->is_function) {
    diagnostics_error(diagnostics, "entry export '%s' does not name a function", entry_name);
    return false;
  }
  entry = wasm_module_find_function(module, entry_export->value);
  if (entry == NULL || entry->is_import || entry->param_count != 0 ||
      (entry->result != WASM_VALUE_NONE && entry->result != WASM_VALUE_I32 && entry->result != WASM_VALUE_I64)) {
    diagnostics_error(diagnostics,
                      "entry export '%s' must refer to a defined () -> (), () -> i32 or () -> i64 "
                      "function",
                      entry_name);
    return false;
  }
  validated->reachable = calloc(module->function_count, sizeof(*validated->reachable));
  if (validated->reachable == NULL) {
    diagnostics_error(diagnostics, "out of memory tracking reachable functions");
    return false;
  }
  if (!validate_function(module, entry, validated->reachable, diagnostics)) {
    validated_module_dispose(validated);
    return false;
  }
  validated->module = module;
  validated->entry = entry;
  return true;
}

/* Releases validation-owned reachability state. */
void validated_module_dispose(ValidatedModule *validated) {
  free(validated->reachable);
  memset(validated, 0, sizeof(*validated));
}
