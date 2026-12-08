/*
 * Vircon32 assembly emitter.
 *
 * This is the only compiler stage that knows the textual spelling of V32 IR
 * nodes. Frontend lowering and future optimization passes operate on typed
 * opcodes and operands instead of parsing or rewriting assembler text.
 */

#include "emitter.h"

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

bool write_vircon_ir_dump(FILE *stream, const VirconIrProgram *program, const char *stage) {
  if (fprintf(stream, "; V32 IR after %s\n", stage) < 0)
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
    if (!emit_node(stream, node))
      return false;
  }
  return true;
}

/* Serializes the structured V32 IR program to one assembler input file. */
bool emit_vircon_assembly(const VirconIrProgram *program, const char *path, bool debug, Diagnostics *diagnostics) {
  FILE *file;
  size_t index;
  bool in_function = false;

  file = fopen(path, "w");
  if (file == NULL) {
    diagnostics_error(diagnostics, "cannot open assembly output '%s'", path);
    return false;
  }
  if (fprintf(file, "; Generated by wasm2vircon. VirconWasm v1.14.\n\n") < 0)
    goto write_failure;
  if (debug && fputs(";@lang wasm\n;@src -\n", file) < 0)
    goto write_failure;
  for (index = 0; index < program->count; ++index) {
    const VirconIrNode *node = &program->nodes[index];
    if (debug && node->is_wasm_function) {
      in_function = true;
      /* v32as recognizes this prefix as a debug function boundary. The
       * alias shares the original label's address and changes no operands. */
      if (fprintf(file, "__function_wasm_%s:\n", node->name + strlen("__wasm_function_")) < 0)
        goto write_failure;
      /* A newline could turn a DWARF filename into assembly. Commas would
       * corrupt v32as's CSV sidecar, so omit those locations as well. */
      if (node->source_file != NULL && node->source_line != 0 &&
          strpbrk(node->source_file, "\r\n,") == NULL) {
        if (fprintf(file, ";@src %s:%" PRIu32, node->source_file, node->source_line) < 0 ||
            (node->source_column != 0 && fprintf(file, ":%" PRIu32, node->source_column) < 0) ||
            fputc('\n', file) == EOF)
          goto write_failure;
      }
    }
    if (!emit_node(file, node)) {
      diagnostics_error(diagnostics, "cannot serialize invalid V32 IR node %zu", index);
      fclose(file);
      return false;
    }
    if (in_function && node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_RET) {
      in_function = false;
      if (fputs(";@src -\n", file) < 0)
        goto write_failure;
    }
  }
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
