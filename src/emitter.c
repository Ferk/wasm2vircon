/*
 * Vircon32 assembly emitter.
 *
 * This is the only compiler stage that knows the textual spelling of V32 IR
 * nodes. Frontend lowering and future optimization passes operate on typed
 * opcodes and operands instead of parsing or rewriting assembler text.
 */

#include "emitter.h"
#include "lowering.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* Canonical assembler spellings are deliberately owned by this emitter. */
static const char *const OPCODE_NAMES[VIRCON_IR_OPCODE_COUNT] = {
    "mov",  "push", "pop",   "call", "ret",   "hlt",  "jmp",  "jt",   "jf",   "wait", "iadd",
    "isub", "imul", "idiv",  "imod", "and",   "or",   "xor",  "shl",  "ieq",  "ine",  "ilt",
    "ile",  "igt",  "ige",   "fadd", "fsub",  "fmul", "fdiv", "fmod", "feq",  "fne",  "flt",
    "fle",  "fgt",  "fge",   "cif",  "cfi",   "fsgn", "fabs", "flr",  "ceil", "round", "sin",
    "acos", "log",  "pow",   "atan2", "imin", "imax", "iabs", "fmin", "fmax", "in",    "out",
    "sets"};

/* Writes one structured register using the official assembler spelling. */
static bool emit_register(FILE *file, VirconIrRegister reg) {
  if (reg >= VIRCON_IR_REGISTER_R0 && reg <= VIRCON_IR_REGISTER_R15)
    return fprintf(file, "R%d", (int)(reg - VIRCON_IR_REGISTER_R0)) >= 0;
  if (reg == VIRCON_IR_REGISTER_SP)
    return fputs("SP", file) >= 0;
  if (reg == VIRCON_IR_REGISTER_BP)
    return fputs("BP", file) >= 0;
  return false;
}

/* Writes an immediate while retaining its chosen human-readable notation. */
static bool emit_integer(FILE *file, uint32_t value, VirconIrIntegerFormat format, unsigned hexadecimal_digits) {
  if (format == VIRCON_IR_INTEGER_SIGNED_DECIMAL)
    return fprintf(file, "%" PRId32, (int32_t)value) >= 0;
  if (format == VIRCON_IR_INTEGER_UNSIGNED_DECIMAL)
    return fprintf(file, "%" PRIu32, value) >= 0;
  if (format == VIRCON_IR_INTEGER_HEXADECIMAL)
    return fprintf(file, "0x%0*" PRIX32, (int)hexadecimal_digits, value) >= 0;
  return false;
}

/* Writes one typed instruction operand, including target memory syntax. */
static bool emit_operand(FILE *file, const VirconIrOperand *operand, bool float_rhs) {
  switch (operand->kind) {
    case VIRCON_IR_OPERAND_REGISTER:
      return emit_register(file, operand->reg);
    case VIRCON_IR_OPERAND_IMMEDIATE:
      if (float_rhs) {
        /* IR immediates are target words. The assembler numerically converts
         * integer literals on float opcodes, so hex bits must become a real
         * decimal float literal. The assembler requires ordinary decimal
         * notation, including a decimal point for integer values and -0. */
        float value;
        if ((operand->immediate & UINT32_C(0x7F800000)) == UINT32_C(0x7F800000))
          return false; /* Nonfinite operands are materialized in registers. */
        memcpy(&value, &operand->immediate, sizeof(value));
        unsigned exponent = (operand->immediate >> 23) & 255u;
        unsigned digits = exponent == 0 ? 149 : exponent < 150 ? 150 - exponent : 0;
        /* A binary32 fraction has at most 149 binary places. This many
         * decimal places represents it exactly; trim redundant zeroes. */
        char literal[192];
        int length = snprintf(literal, sizeof(literal), "%.*f", (int)digits, (double)value);
        if (length < 0 || (size_t)length >= sizeof(literal))
          return false;
        if (digits == 0)
          return fprintf(file, "%s.0", literal) >= 0;
        while (length >= 2 && literal[length - 1] == '0' && literal[length - 2] != '.')
          literal[--length] = '\0';
        return fputs(literal, file) >= 0;
      }
      return emit_integer(file, operand->immediate, operand->integer_format, operand->hexadecimal_digits);
    case VIRCON_IR_OPERAND_SYMBOL:
      return operand->symbol != NULL && fputs(operand->symbol, file) >= 0;
    case VIRCON_IR_OPERAND_MEMORY_REGISTER:
      if (fputc('[', file) == EOF || !emit_register(file, operand->reg))
        return false;
      if (operand->has_displacement && fprintf(file, "%+" PRId32, operand->displacement) < 0)
        return false;
      return fputc(']', file) != EOF;
    case VIRCON_IR_OPERAND_MEMORY_ABSOLUTE:
      if (fputc('[', file) == EOF ||
          !emit_integer(file, operand->immediate, operand->integer_format, operand->hexadecimal_digits))
        return false;
      return fputc(']', file) != EOF;
  }
  return false;
}

/* Serializes one structured V32 IR node without exposing formatting upstream. */
static bool emit_node(FILE *file, const VirconIrNode *node) {
  size_t index;
  const char *opcode;

  if (node->kind == VIRCON_IR_NODE_LABEL)
    return node->name != NULL && fprintf(file, "%s:\n", node->name) >= 0;
  if (node->kind == VIRCON_IR_NODE_POINTER)
    return node->name != NULL && fprintf(file, "  pointer %s\n", node->name) >= 0;
  if (node->kind != VIRCON_IR_NODE_INSTRUCTION || node->operand_count > 2)
    return false;

  opcode = node->opcode < VIRCON_IR_OPCODE_COUNT ? OPCODE_NAMES[node->opcode] : NULL;
  if (opcode == NULL || fprintf(file, "  %s", opcode) < 0)
    return false;
  bool float_rhs = (node->opcode >= VIRCON_IR_OPCODE_FADD && node->opcode <= VIRCON_IR_OPCODE_FGE) ||
                   node->opcode == VIRCON_IR_OPCODE_FMIN || node->opcode == VIRCON_IR_OPCODE_FMAX ||
                   node->opcode == VIRCON_IR_OPCODE_POW || node->opcode == VIRCON_IR_OPCODE_ATAN2;
  for (index = 0; index < node->operand_count; ++index) {
    if (fputs(index == 0 ? " " : ", ", file) < 0 || !emit_operand(file, &node->operands[index], float_rhs && index == 1))
      return false;
  }
  if (node->comment != NULL && fprintf(file, "  ; %s", node->comment) < 0)
    return false;
  return fputc('\n', file) != EOF;
}

/* Keep source boundaries attached to finalized instructions and labels. */
typedef struct DebugEmission {
  const char *function;
  const VirconIrNode *location;
  bool variable_scope;
  const WasmFunction *frame;
  const WasmFunction *ranged_frame;
  uint32_t previous_wasm_address;
  size_t lexical_scope;
  VirconIrDebugHome homes[VIRCON_IR_FRAME_SLOT_LIMIT];
  size_t home_count;
  VirconIrDebugHome loop_homes[VIRCON_IR_LOOP_HOME_LIMIT];
  size_t loop_home_count;
} DebugEmission;

enum { DEBUG_HIDDEN = -2, DEBUG_UNAVAILABLE = -1 };

static int64_t variable_location_at(const WasmDebugVariable *variable, uint32_t address) {
  if (address < variable->visible_from)
    return DEBUG_HIDDEN;
  for (size_t i = 0; i < variable->range_count && variable->ranges[i].start <= address; ++i)
    if (address < variable->ranges[i].end)
      return variable->ranges[i].location;
  return DEBUG_UNAVAILABLE;
}

static size_t count_scope_variables(const WasmFunction *function, size_t scope, const char *name) {
  size_t count = 0;
  for (size_t i = 0; i < function->debug_variable_count; ++i) {
    const WasmDebugVariable *variable = &function->debug_variables[i];
    count += variable->scope == scope && strcmp(variable->name, name) == 0;
  }
  return count;
}

static bool open_frame_scope(FILE *file, DebugEmission *debug) {
  if (debug->variable_scope)
    return true;
  if (fputs(";@scope {\n", file) < 0)
    return false;
  debug->variable_scope = true;
  return true;
}

static const VirconIrDebugHome *debug_home_for_slot(const VirconIrDebugHome *homes, size_t count, int slot) {
  for (size_t i = 0; i < count; ++i)
    if (homes[i].slot == slot)
      return &homes[i];
  return NULL;
}

static bool apply_debug_homes(DebugEmission *debug, const VirconIrNode *node) {
  if (node->debug_home_count == 0)
    return true;
  if (node->kind == VIRCON_IR_NODE_LABEL) {
    /* A loop's dedicated homes shadow the allocator's current homes only
     * in the fast copy. The checked label removes the whole override. */
    if (node->debug_home_count > VIRCON_IR_LOOP_HOME_LIMIT)
      return false;
    debug->loop_home_count = node->debug_homes[0].reg == VIRCON_IR_DEBUG_FRAME_SLOT ? 0 : node->debug_home_count;
    memcpy(debug->loop_homes, node->debug_homes, debug->loop_home_count * sizeof(*debug->loop_homes));
    return true;
  }
  for (size_t i = 0; i < node->debug_home_count; ++i) {
    VirconIrDebugHome home = node->debug_homes[i];
    size_t index = 0;
    while (index < debug->home_count && debug->homes[index].slot != home.slot)
      ++index;
    if (index == debug->home_count) {
      if (index == VIRCON_IR_FRAME_SLOT_LIMIT)
        return false;
      ++debug->home_count;
    }
    debug->homes[index] = home;
  }
  return true;
}

static const VirconIrDebugHome *active_debug_home(const DebugEmission *debug, int slot) {
  const VirconIrDebugHome *loop = debug_home_for_slot(debug->loop_homes, debug->loop_home_count, slot);
  return loop != NULL ? loop : debug_home_for_slot(debug->homes, debug->home_count, slot);
}

static bool emit_debug_home(FILE *file, DebugEmission *debug, const WasmFunction *function,
                            const char *name, WasmValueType type, bool is_unsigned,
                            int64_t location, bool linear_memory) {
  if (!open_frame_scope(file, debug))
    return false;
  bool available = location != DEBUG_UNAVAILABLE;
  const char *type_name = type == WASM_VALUE_F32 ? "float" : is_unsigned ? "uint" : "int";
  if (linear_memory && available) {
    if (type == WASM_VALUE_I64)
      type_name = "struct:i64:2{lo:uint@0;hi:uint@1}";
    return fprintf(file, ";@var %s loc=@0x%08" PRIX32 " type=%s\n", name, (uint32_t)location, type_name) >= 0;
  }
  int slot = available ? vircon_frame_slot(function, (uint32_t)location) : 0;
  const VirconIrDebugHome *home = active_debug_home(debug, slot);
  if (type == WASM_VALUE_I64) {
    /* A parameter's high word is above its low word. Local pairs grow
     * downward, so their aggregate starts at the high word instead. */
    bool parameter = available && (uint64_t)location < function->param_count;
    int high = slot + (parameter ? 1 : -1);
    if (!available || home != NULL || active_debug_home(debug, high) != NULL)
      return fprintf(file, ";@var %s loc=- optimized-out\n", name) >= 0;
    return fprintf(file, ";@var %s loc=BP%+d type=struct:i64:2{lo:uint@%d;hi:uint@%d}\n",
                   name, parameter ? slot : high, parameter ? 0 : 1, parameter ? 1 : 0) >= 0;
  }
  if (!available || (home != NULL && home->reg < 0))
    return fprintf(file, ";@var %s loc=- type=%s optimized-out\n", name, type_name) >= 0;
  if (home != NULL)
    return fprintf(file, ";@var %s loc=R%d type=%s\n", name, home->reg, type_name) >= 0;
  return fprintf(file, ";@var %s loc=BP%+d type=%s\n", name, slot, type_name) >= 0;
}

static bool emit_debug_variables(FILE *file, DebugEmission *debug, const WasmFunction *function, bool include_locals,
                                 const VirconIrNode *node, bool changes_only) {
  if (function->debug_locals == NULL)
    return true;
  size_t count = function->param_count + (include_locals ? function->local_count : 0);
  for (size_t i = 0; i < count; ++i) {
    const WasmDebugLocal *local = &function->debug_locals[i];
    WasmValueType type = i < function->param_count ? function->params[i] : function->locals[i - function->param_count];
    if (local->name == NULL || (type != WASM_VALUE_I32 && type != WASM_VALUE_F32 && type != WASM_VALUE_I64) ||
        count_scope_variables(function, 0, local->name) == 1)
      continue;
    int slot = vircon_frame_slot(function, (uint32_t)i);
    if (changes_only && debug_home_for_slot(node->debug_homes, node->debug_home_count, slot) == NULL)
      continue;
    if (type == WASM_VALUE_I64 && i >= function->param_count &&
        (active_debug_home(debug, slot) != NULL || active_debug_home(debug, slot - 1) != NULL))
      continue; /* A named aggregate needs both words in the frame. */
    bool ambiguous = false;
    for (size_t other = 0; other < count; ++other)
      if (other != i && function->debug_locals[other].name != NULL &&
          strcmp(local->name, function->debug_locals[other].name) == 0) {
        ambiguous = true;
        break;
      }
    if (!ambiguous && !emit_debug_home(file, debug, function, local->name, type, local->is_unsigned, i, false))
      return false;
  }
  return true;
}

static bool scope_contains_address(const WasmDebugScope *scope, uint32_t address) {
  for (size_t i = 0; i < scope->range_count && scope->ranges[i].start <= address; ++i)
    if (address < scope->ranges[i].end)
      return true;
  return false;
}

static size_t lexical_scope_at(const WasmFunction *function, uint32_t address) {
  size_t scope = 0;
  for (;;) {
    size_t child = 0;
    for (size_t i = 0; i < function->debug_scope_count; ++i) {
      const WasmDebugScope *block = &function->debug_scopes[i];
      if (block->parent == scope && scope_contains_address(block, address)) {
        if (child != 0)
          return scope; /* DWARF gives no unique child when siblings overlap. */
        child = i + 1;
      }
    }
    if (child == 0)
      return scope;
    scope = child;
  }
}

static size_t scope_depth(const WasmFunction *function, size_t scope) {
  return scope == 0 ? 0 : function->debug_scopes[scope - 1].depth;
}

static size_t scope_parent(const WasmFunction *function, size_t scope) {
  return function->debug_scopes[scope - 1].parent;
}

static size_t common_scope(const WasmFunction *function, size_t left, size_t right) {
  while (left != right) {
    if (scope_depth(function, left) >= scope_depth(function, right))
      left = scope_parent(function, left);
    else
      right = scope_parent(function, right);
  }
  return left;
}

static bool emit_scope_variables(FILE *file, DebugEmission *debug, size_t scope, uint32_t address) {
  const WasmFunction *function = debug->ranged_frame;
  for (size_t i = 0; i < function->debug_variable_count; ++i) {
    const WasmDebugVariable *variable = &function->debug_variables[i];
    int64_t location = variable_location_at(variable, address);
    if (variable->scope == scope && location != DEBUG_HIDDEN &&
        count_scope_variables(function, scope, variable->name) == 1 &&
        !emit_debug_home(file, debug, function, variable->name, variable->type, variable->is_unsigned,
                         location, variable->linear_memory))
      return false;
  }
  return true;
}

static bool close_lexical_scopes(FILE *file, DebugEmission *debug, size_t keep) {
  while (debug->lexical_scope != keep) {
    if (fputs(";@scope }\n", file) < 0)
      return false;
    debug->lexical_scope = scope_parent(debug->ranged_frame, debug->lexical_scope);
  }
  return true;
}

/* Source scopes can be fragmented in native instruction order. Keep the
 * common enclosing scopes, reopening from the first whose variables change
 * so that a new record always lands in its own lexical scope. */
static bool emit_ranged_variables(FILE *file, DebugEmission *debug, uint32_t address, bool refresh_frame) {
  const WasmFunction *function = debug->ranged_frame;
  size_t next = lexical_scope_at(function, address);
  size_t keep = common_scope(function, debug->lexical_scope, next);
  for (size_t i = 0; i < function->debug_variable_count; ++i) {
    const WasmDebugVariable *variable = &function->debug_variables[i];
    if (common_scope(function, variable->scope, keep) != variable->scope ||
        variable_location_at(variable, address) == variable_location_at(variable, debug->previous_wasm_address))
      continue;
    if (variable->scope == 0)
      refresh_frame = true;
    else
      keep = scope_parent(function, variable->scope);
  }
  if (!close_lexical_scopes(file, debug, refresh_frame ? 0 : keep))
    return false;
  if (refresh_frame) {
    if (debug->variable_scope && fputs(";@scope }\n", file) < 0)
      return false;
    debug->variable_scope = false;
    if (!emit_debug_variables(file, debug, function, true, NULL, false) || !emit_scope_variables(file, debug, 0, address))
      return false;
  }
  while (debug->lexical_scope != next) {
    size_t child = next;
    while (scope_parent(function, child) != debug->lexical_scope)
      child = scope_parent(function, child);
    if (!open_frame_scope(file, debug) || fputs(";@scope {\n", file) < 0 ||
        !emit_scope_variables(file, debug, child, address))
      return false;
    debug->lexical_scope = child;
  }
  debug->previous_wasm_address = address;
  return true;
}

static bool path_separator(char c) {
  return c == '/' || c == '\\';
}

static const char *mapped_suffix(const DebugPrefixMap *map, const char *file) {
  size_t length = map->from_length;
  if (length == 1 && map->from[0] == '.') {
    if (path_separator(file[0]) || (file[0] != '\0' && file[1] == ':'))
      return NULL;
    return file[0] == '.' && path_separator(file[1]) ? file + 2 : file;
  }
  for (size_t i = 0; i < length; ++i)
    if (map->from[i] != file[i] && !(path_separator(map->from[i]) && path_separator(file[i])))
      return NULL;
  if (file[length] != '\0' && !path_separator(file[length]) && !path_separator(map->from[length - 1]))
    return NULL;
  const char *suffix = file + length;
  while (path_separator(*suffix))
    ++suffix;
  return suffix;
}

static bool emit_source_location(FILE *file, const VirconIrNode *node, const DebugPrefixMaps *maps) {
  const char *path = node->debug_file;
  const char *prefix = "";
  size_t best = 0;
  for (size_t i = 0; i < maps->count; ++i) {
    const DebugPrefixMap *map = &maps->items[i];
    const char *suffix = mapped_suffix(map, node->debug_file);
    size_t specificity = map->from_length == 1 && map->from[0] == '.' ? 0 : map->from_length;
    if (suffix != NULL && specificity >= best) {
      best = specificity;
      prefix = map->to;
      path = suffix;
    }
  }
  size_t length = strlen(prefix);
  const char *separator = length != 0 && *path != '\0' && !path_separator(prefix[length - 1]) ? "/" : "";
  return fprintf(file, ";@src %s%s%s:%" PRIu32 ":%" PRIu32 "\n",
                 prefix, separator, path, node->debug_line, node->debug_column) >= 0;
}

static bool emit_debug_node(FILE *file, const VirconIrNode *node, DebugEmission *debug, const DebugPrefixMaps *maps) {
  const VirconIrNode *previous = debug->location;
  if (node->debug_file != NULL &&
      (previous == NULL || previous->debug_line != node->debug_line || previous->debug_column != node->debug_column ||
       strcmp(previous->debug_file, node->debug_file) != 0)) {
    if (!emit_source_location(file, node, maps))
      return false;
    debug->location = node;
  }
  if (node->debug_function_entry) {
    if (debug->function != NULL || node->kind != VIRCON_IR_NODE_LABEL || node->name == NULL ||
        strncmp(node->name, "__function_", 11) != 0)
      return false;
    debug->function = node->name;
  }
  if (node->kind == VIRCON_IR_NODE_INSTRUCTION &&
      node->opcode == VIRCON_IR_OPCODE_POP && node->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
      node->operands[0].reg == VIRCON_IR_REGISTER_BP) {
    if (!close_lexical_scopes(file, debug, 0) || (debug->variable_scope && fputs(";@scope }\n", file) < 0))
      return false;
    debug->variable_scope = false;
    debug->frame = NULL;
    debug->ranged_frame = NULL;
    debug->home_count = 0;
    debug->loop_home_count = 0;
  }
  bool homes_changed = node->debug_frame == NULL && node->debug_home_count != 0 && debug->frame != NULL;
  if (homes_changed && !apply_debug_homes(debug, node))
    return false;
  if (debug->ranged_frame != NULL && (node->kind == VIRCON_IR_NODE_INSTRUCTION || homes_changed)) {
    /* A synthetic instruction with no verified offset ends any active home. */
    if ((homes_changed || node->debug_wasm_address != debug->previous_wasm_address) &&
        !emit_ranged_variables(file, debug, node->debug_wasm_address, homes_changed))
      return false;
  } else if (homes_changed && !emit_debug_variables(file, debug, debug->frame, true, node, true)) {
    return false;
  }
  if (!emit_node(file, node))
    return false;
  if (node->debug_frame != NULL) {
    debug->frame = node->debug_frame;
    if (!apply_debug_homes(debug, node) ||
        !emit_debug_variables(file, debug, node->debug_frame, node->debug_frame_locals, node, false))
      return false;
    if (node->debug_frame_locals && node->debug_frame->debug_variable_count != 0)
      debug->ranged_frame = node->debug_frame;
  }
  if (node->debug_function_end) {
    if (debug->function == NULL || fprintf(file, ";@fn %s\n;@src -\n", debug->function) < 0)
      return false;
    *debug = (DebugEmission){0};
  }
  return true;
}

static bool emit_debug_header(FILE *file, const VirconIrProgram *program) {
  for (size_t i = 0; i < program->count; ++i)
    if (program->nodes[i].debug_function_entry)
      return fputs(";@lang wasm\n;@src -\n", file) >= 0;
  return true;
}

bool write_vircon_ir_dump(FILE *stream, const VirconIrProgram *program, const char *stage,
                          const DebugPrefixMaps *maps) {
  DebugEmission debug = {0};
  if (fprintf(stream, "; V32 IR after %s\n", stage) < 0 || !emit_debug_header(stream, program))
    return false;
  for (size_t i = 0; i < program->count; ++i) {
    const VirconIrNode *node = &program->nodes[i];
    if (node->frame_zero_words != 0 &&
        fprintf(stream, "  ; frame-zero-words: %" PRIu32 "\n", node->frame_zero_words) < 0)
      return false;
    for (size_t j = 0; j < node->operand_count; ++j)
      if (node->operands[j].is_linear_memory &&
          fprintf(stream, "  ; operand %zu: linear memory\n", j + 1) < 0)
        return false;
    if (!emit_debug_node(stream, node, &debug, maps))
      return false;
  }
  return debug.function == NULL;
}

/* Serializes the structured V32 IR program to one assembler input file. */
bool emit_vircon_assembly(const VirconIrProgram *program, const char *path,
                          const DebugPrefixMaps *maps, Diagnostics *diagnostics) {
  FILE *file;
  size_t index;
  DebugEmission debug = {0};

  file = fopen(path, "w");
  if (file == NULL) {
    diagnostics_error(diagnostics, "cannot open assembly output '%s'", path);
    return false;
  }
  if (fprintf(file, "; Generated by wasm2vircon. VirconWasm v1.14.\n\n") < 0 || !emit_debug_header(file, program))
    goto write_failure;
  for (index = 0; index < program->count; ++index)
    if (!emit_debug_node(file, &program->nodes[index], &debug, maps)) {
      diagnostics_error(diagnostics, "cannot serialize invalid V32 IR node %zu", index);
      fclose(file);
      return false;
    }
  if (debug.function != NULL)
    goto write_failure;
  if (fclose(file) != 0) {
    diagnostics_error(diagnostics, "could not finish assembly output '%s'", path);
    return false;
  }
  return true;

write_failure:
  diagnostics_error(diagnostics, "could not write assembly output '%s'", path);
  fclose(file);
  return false;
}
