/* Structured V32 IR storage plus strict decoding of compiler-generated operations. */

#include "vircon_ir.h"
#include "target_layout.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Legacy selector spellings accepted only by the strict lowering adapter. */
static const char *const GENERATED_OPCODE_NAMES[VIRCON_IR_OPCODE_COUNT] = {
    "mov",  "push", "pop",   "call", "ret",   "hlt",  "jmp",  "jt",   "jf",   "wait", "iadd",
    "isub", "imul", "idiv",  "imod", "and",   "or",   "xor",  "shl",  "ieq",  "ine",  "ilt",
    "ile",  "igt",  "ige",   "fadd", "fsub",  "fmul", "fdiv", "fmod", "feq",  "fne",  "flt",
    "fle",  "fgt",  "fge",   "cif",  "cfi",   "fsgn", "fabs", "flr",  "ceil", "round", "sin",
    "acos", "log",  "pow",   "atan2", "imin", "imax", "iabs", "fmin", "fmax", "in",    "out",
    "sets"};

/* Copies one null-terminated identifier into IR-owned storage. */
static char *copy_string(const char *text) {
  size_t size;
  char *copy;
  if (text == NULL)
    return NULL;
  size = strlen(text) + 1;
  copy = malloc(size);
  if (copy != NULL)
    memcpy(copy, text, size);
  return copy;
}

/* Removes leading and trailing ASCII whitespace in place. */
static char *trim(char *text) {
  char *end;
  while (isspace((unsigned char)*text))
    ++text;
  end = text + strlen(text);
  while (end != text && isspace((unsigned char)end[-1]))
    --end;
  *end = '\0';
  return text;
}

/* Releases heap fields owned by one node without touching program storage. */
static void dispose_node(VirconIrNode *node) {
  size_t index;
  free(node->name);
  free(node->comment);
  free(node->debug_homes);
  for (index = 0; index < node->operand_count; ++index)
    free(node->operands[index].symbol);
  memset(node, 0, sizeof(*node));
}

/* Moves one fully owned node into the program's growable sequence. */
static bool append_node(VirconIrProgram *program, VirconIrNode *node, Diagnostics *diagnostics) {
  VirconIrNode *nodes;
  size_t capacity;
  if (program->count == program->capacity) {
    capacity = program->capacity == 0 ? 32 : program->capacity * 2;
    if (capacity < program->capacity || capacity > SIZE_MAX / sizeof(*nodes)) {
      diagnostics_error(diagnostics, "V32 IR is too large to represent");
      dispose_node(node);
      return false;
    }
    nodes = realloc(program->nodes, capacity * sizeof(*nodes));
    if (nodes == NULL) {
      diagnostics_error(diagnostics, "out of memory while building V32 IR");
      dispose_node(node);
      return false;
    }
    program->nodes = nodes;
    program->capacity = capacity;
  }
  program->nodes[program->count++] = *node;
  memset(node, 0, sizeof(*node));
  return true;
}

/* Converts one canonical register spelling into its enum value. */
static bool parse_register(const char *text, VirconIrRegister *reg) {
  char *end;
  long index;
  if (strcmp(text, "SP") == 0) {
    *reg = VIRCON_IR_REGISTER_SP;
    return true;
  }
  if (strcmp(text, "BP") == 0) {
    *reg = VIRCON_IR_REGISTER_BP;
    return true;
  }
  if (text[0] != 'R' || !isdigit((unsigned char)text[1]))
    return false;
  errno = 0;
  index = strtol(text + 1, &end, 10);
  if (errno != 0 || *end != '\0' || index < 0 || index > 15)
    return false;
  *reg = (VirconIrRegister)(VIRCON_IR_REGISTER_R0 + index);
  return true;
}

/* Parses a signed, unsigned, or hexadecimal 32-bit immediate. */
static bool parse_immediate(const char *text, uint32_t *value, VirconIrIntegerFormat *format,
                            unsigned *hexadecimal_digits) {
  char *end;
  unsigned long long unsigned_value;
  long long signed_value;
  errno = 0;
  if (text[0] == '-' || text[0] == '+') {
    signed_value = strtoll(text, &end, 10);
    if (errno != 0 || *end != '\0' || signed_value < INT32_MIN || signed_value > INT32_MAX)
      return false;
    *value = (uint32_t)(int32_t)signed_value;
    *format = VIRCON_IR_INTEGER_SIGNED_DECIMAL;
    *hexadecimal_digits = 0;
    return true;
  }
  if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
    unsigned_value = strtoull(text + 2, &end, 16);
    if (errno != 0 || *end != '\0' || end == text + 2 || unsigned_value > UINT32_MAX)
      return false;
    *value = (uint32_t)unsigned_value;
    *format = VIRCON_IR_INTEGER_HEXADECIMAL;
    *hexadecimal_digits = (unsigned)strlen(text + 2);
    return true;
  }
  unsigned_value = strtoull(text, &end, 10);
  if (errno != 0 || *end != '\0' || end == text || unsigned_value > UINT32_MAX)
    return false;
  *value = (uint32_t)unsigned_value;
  *format = VIRCON_IR_INTEGER_UNSIGNED_DECIMAL;
  *hexadecimal_digits = 0;
  return true;
}

/* Parses a register-relative or absolute memory address without brackets. */
static bool parse_memory_operand(char *text, VirconIrOperand *operand) {
  VirconIrRegister reg;
  char *sign = NULL;
  uint32_t displacement;
  VirconIrIntegerFormat format;
  unsigned hexadecimal_digits;
  char *cursor;

  if (parse_register(text, &reg)) {
    operand->kind = VIRCON_IR_OPERAND_MEMORY_REGISTER;
    operand->reg = reg;
    return true;
  }
  for (cursor = text + 1; *cursor != '\0'; ++cursor)
    if (*cursor == '+' || *cursor == '-') {
      sign = cursor;
      break;
    }
  if (sign != NULL) {
    int32_t signed_displacement;
    char sign_character = *sign;
    *sign = '\0';
    if (!parse_register(text, &reg) || !parse_immediate(sign + 1, &displacement, &format, &hexadecimal_digits) ||
        format == VIRCON_IR_INTEGER_HEXADECIMAL || displacement > INT32_MAX)
      return false;
    signed_displacement = (int32_t)displacement;
    operand->kind = VIRCON_IR_OPERAND_MEMORY_REGISTER;
    operand->reg = reg;
    operand->displacement = sign_character == '-' ? -signed_displacement : signed_displacement;
    operand->has_displacement = true;
    return true;
  }
  if (!parse_immediate(text, &operand->immediate, &operand->integer_format, &operand->hexadecimal_digits))
    return false;
  operand->kind = VIRCON_IR_OPERAND_MEMORY_ABSOLUTE;
  return true;
}

/* Parses one typed register, constant, symbol, or memory operand. */
static bool parse_operand(char *text, VirconIrOperand *operand) {
  size_t length;
  text = trim(text);
  length = strlen(text);
  if (length >= 2 && text[0] == '[' && text[length - 1] == ']') {
    text[length - 1] = '\0';
    return parse_memory_operand(trim(text + 1), operand);
  }
  if (parse_register(text, &operand->reg)) {
    operand->kind = VIRCON_IR_OPERAND_REGISTER;
    return true;
  }
  if (parse_immediate(text, &operand->immediate, &operand->integer_format, &operand->hexadecimal_digits)) {
    operand->kind = VIRCON_IR_OPERAND_IMMEDIATE;
    return true;
  }
  if (*text == '\0')
    return false;
  operand->kind = VIRCON_IR_OPERAND_SYMBOL;
  operand->symbol = copy_string(text);
  return operand->symbol != NULL;
}

/* Finds a supported opcode by its canonical assembler spelling. */
static bool parse_opcode(const char *name, VirconIrOpcode *opcode) {
  size_t index;
  for (index = 0; index < VIRCON_IR_OPCODE_COUNT; ++index)
    if (strcmp(name, GENERATED_OPCODE_NAMES[index]) == 0) {
      *opcode = (VirconIrOpcode)index;
      return true;
    }
  return false;
}

/* Initializes an empty program. */
void vircon_ir_init(VirconIrProgram *program) { memset(program, 0, sizeof(*program)); }

/* Releases every structured node and the program's backing allocation. */
void vircon_ir_dispose(VirconIrProgram *program) {
  size_t index;
  for (index = 0; index < program->count; ++index)
    dispose_node(&program->nodes[index]);
  free(program->nodes);
  memset(program, 0, sizeof(*program));
}

/* Copies one structured instruction so callers retain ownership of operands. */
bool vircon_ir_append_instruction(VirconIrProgram *program, VirconIrOpcode opcode, const VirconIrOperand *operands,
                                  size_t operand_count, const char *comment, Diagnostics *diagnostics) {
  VirconIrNode node = {0};
  size_t index;

  if (opcode >= VIRCON_IR_OPCODE_COUNT || operand_count > 2 || (operand_count != 0 && operands == NULL)) {
    diagnostics_error(diagnostics, "internal error: invalid structured V32 instruction");
    return false;
  }
  node.kind = VIRCON_IR_NODE_INSTRUCTION;
  node.opcode = opcode;
  node.operand_count = operand_count;
  for (index = 0; index < operand_count; ++index) {
    node.operands[index] = operands[index];
    node.operands[index].symbol = NULL;
    if (operands[index].kind == VIRCON_IR_OPERAND_SYMBOL) {
      node.operands[index].symbol = copy_string(operands[index].symbol);
      if (node.operands[index].symbol == NULL)
        goto out_of_memory;
    }
  }
  if (comment != NULL) {
    node.comment = copy_string(comment);
    if (node.comment == NULL)
      goto out_of_memory;
  }
  return append_node(program, &node, diagnostics);

out_of_memory:
  diagnostics_error(diagnostics, "out of memory recording structured V32 instruction");
  dispose_node(&node);
  return false;
}

/* Appends one structured label. */
bool vircon_ir_append_label(VirconIrProgram *program, const char *name, Diagnostics *diagnostics) {
  VirconIrNode node = {0};
  node.kind = VIRCON_IR_NODE_LABEL;
  node.name = copy_string(name);
  if (node.name == NULL) {
    diagnostics_error(diagnostics, "out of memory recording V32 IR label");
    return false;
  }
  return append_node(program, &node, diagnostics);
}

/* Appends one structured immutable pointer-data entry. */
bool vircon_ir_append_pointer(VirconIrProgram *program, const char *target, Diagnostics *diagnostics) {
  VirconIrNode node = {0};
  node.kind = VIRCON_IR_NODE_POINTER;
  node.name = copy_string(target);
  if (node.name == NULL) {
    diagnostics_error(diagnostics, "out of memory recording V32 IR pointer");
    return false;
  }
  return append_node(program, &node, diagnostics);
}

/* Strictly converts one compiler-generated assembly-shaped operation into IR. */
bool vircon_ir_append_generated_instruction(VirconIrProgram *program, char *text, Diagnostics *diagnostics) {
  VirconIrNode node = {0};
  char *operation = trim(text);
  char *comment = strchr(operation, ';');
  char *operands;
  char *comma;

  node.kind = VIRCON_IR_NODE_INSTRUCTION;
  if (comment != NULL) {
    *comment++ = '\0';
    comment = trim(comment);
    node.comment = copy_string(comment);
    if (node.comment == NULL)
      goto out_of_memory;
  }
  operation = trim(operation);
  operands = operation;
  while (*operands != '\0' && !isspace((unsigned char)*operands))
    ++operands;
  if (*operands != '\0')
    *operands++ = '\0';
  operands = trim(operands);
  if (!parse_opcode(operation, &node.opcode)) {
    diagnostics_error(diagnostics, "internal error: unsupported V32 IR opcode '%s'", operation);
    goto fail;
  }
  if (*operands != '\0') {
    comma = strchr(operands, ',');
    if (comma != NULL)
      *comma++ = '\0';
    if (!parse_operand(operands, &node.operands[0])) {
      diagnostics_error(diagnostics, "internal error: invalid first operand for V32 opcode '%s'", operation);
      goto fail;
    }
    node.operand_count = 1;
    if (comma != NULL) {
      if (strchr(comma, ',') != NULL || !parse_operand(comma, &node.operands[1])) {
        diagnostics_error(diagnostics, "internal error: invalid second operand for V32 opcode '%s'", operation);
        goto fail;
      }
      node.operand_count = 2;
    }
  }
  free(text);
  return append_node(program, &node, diagnostics);

out_of_memory:
  diagnostics_error(diagnostics, "out of memory decoding compiler-generated V32 IR");
fail:
  dispose_node(&node);
  free(text);
  return false;
}

/* Returns whether an operand names a compiler frame word through BP. */
static bool frame_slot_operand(const VirconIrOperand *operand, int32_t *slot) {
  if (operand->kind != VIRCON_IR_OPERAND_MEMORY_REGISTER || operand->reg != VIRCON_IR_REGISTER_BP)
    return false;
  *slot = operand->has_displacement ? operand->displacement : 0;
  return true;
}

/* Returns whether an opcode replaces the value of its first register operand. */
static bool opcode_writes_first_register(VirconIrOpcode opcode) {
  switch (opcode) {
  case VIRCON_IR_OPCODE_MOV:
  case VIRCON_IR_OPCODE_POP:
  case VIRCON_IR_OPCODE_IADD:
  case VIRCON_IR_OPCODE_ISUB:
  case VIRCON_IR_OPCODE_IMUL:
  case VIRCON_IR_OPCODE_IDIV:
  case VIRCON_IR_OPCODE_IMOD:
  case VIRCON_IR_OPCODE_AND:
  case VIRCON_IR_OPCODE_OR:
  case VIRCON_IR_OPCODE_XOR:
  case VIRCON_IR_OPCODE_SHL:
  case VIRCON_IR_OPCODE_IEQ:
  case VIRCON_IR_OPCODE_INE:
  case VIRCON_IR_OPCODE_ILT:
  case VIRCON_IR_OPCODE_ILE:
  case VIRCON_IR_OPCODE_IGT:
  case VIRCON_IR_OPCODE_IGE:
  case VIRCON_IR_OPCODE_FADD:
  case VIRCON_IR_OPCODE_FSUB:
  case VIRCON_IR_OPCODE_FMUL:
  case VIRCON_IR_OPCODE_FDIV:
  case VIRCON_IR_OPCODE_FMOD:
  case VIRCON_IR_OPCODE_FEQ:
  case VIRCON_IR_OPCODE_FNE:
  case VIRCON_IR_OPCODE_FLT:
  case VIRCON_IR_OPCODE_FLE:
  case VIRCON_IR_OPCODE_FGT:
  case VIRCON_IR_OPCODE_FGE:
  case VIRCON_IR_OPCODE_CIF:
  case VIRCON_IR_OPCODE_CFI:
  case VIRCON_IR_OPCODE_FSGN:
  case VIRCON_IR_OPCODE_FABS:
  case VIRCON_IR_OPCODE_FLR:
  case VIRCON_IR_OPCODE_CEIL:
  case VIRCON_IR_OPCODE_ROUND:
  case VIRCON_IR_OPCODE_SIN:
  case VIRCON_IR_OPCODE_ACOS:
  case VIRCON_IR_OPCODE_LOG:
  case VIRCON_IR_OPCODE_POW:
  case VIRCON_IR_OPCODE_ATAN2:
  case VIRCON_IR_OPCODE_IMIN:
  case VIRCON_IR_OPCODE_IMAX:
  case VIRCON_IR_OPCODE_IABS:
  case VIRCON_IR_OPCODE_FMIN:
  case VIRCON_IR_OPCODE_FMAX:
  case VIRCON_IR_OPCODE_IN:
    return true;
  default:
    return false;
  }
}

/* One symbolic value currently stored in a compiler frame word. */
typedef struct FrameValueFact {
  int32_t slot;
  uint64_t value;
  bool constant_known;
  uint32_t constant;
} FrameValueFact;

/* Finds or creates the symbolic-value entry for one BP-relative frame word. */
static FrameValueFact *frame_value_fact(FrameValueFact *facts, size_t *count, int32_t slot) {
  size_t index;
  for (index = 0; index < *count; ++index)
    if (facts[index].slot == slot)
      return &facts[index];
  if (*count == 128)
    return NULL;
  facts[*count] = (FrameValueFact){.slot = slot};
  return &facts[(*count)++];
}

/* Invalidates every local value fact at a control-flow join or register-clobbering operation. */
static void clear_value_facts(uint64_t *register_values, bool *register_constant_known,
                              size_t *frame_value_count) {
  memset(register_values, 0, sizeof(uint64_t) * (VIRCON_IR_REGISTER_BP + 1));
  memset(register_constant_known, 0, sizeof(bool) * (VIRCON_IR_REGISTER_BP + 1));
  *frame_value_count = 0;
}

/* Invalidates only frame-memory facts after a store whose target could alias a frame word.
 * A Vircon32 store never changes a general register, so its symbolic and constant register
 * facts remain valid. Keeping them lets adjacent static-data stores reuse one immediate. */
static void clear_frame_value_facts(size_t *frame_value_count) { *frame_value_count = 0; }

/* Returns whether a register is one of the sixteen general target registers. */
static bool is_general_register(VirconIrRegister reg) {
  return reg >= VIRCON_IR_REGISTER_R0 && reg <= VIRCON_IR_REGISTER_R15;
}

/* Finds a still-live general register containing one compiler-tracked symbolic value. */
static bool find_register_holding_value(const uint64_t *register_values, uint64_t value,
                                        VirconIrRegister excluded, VirconIrRegister *result) {
  VirconIrRegister reg;

  if (value == 0)
    return false;
  for (reg = VIRCON_IR_REGISTER_R0; reg <= VIRCON_IR_REGISTER_R15; ++reg) {
    if (reg != excluded && register_values[reg] == value) {
      *result = reg;
      return true;
    }
  }
  return false;
}

/* Interprets one target word as signed two's-complement without relying on an
 * implementation-defined unsigned-to-signed conversion. */
static int32_t signed_word(uint32_t value) {
  int32_t result;
  memcpy(&result, &value, sizeof(result));
  return result;
}

/* Returns a known immediate or register value for local constant folding. */
static bool constant_operand_value(const VirconIrOperand *operand, const bool *register_constant_known,
                                   const uint32_t *register_constants, uint32_t *value) {
  if (operand->kind == VIRCON_IR_OPERAND_IMMEDIATE) {
    *value = operand->immediate;
    return true;
  }
  if (operand->kind == VIRCON_IR_OPERAND_REGISTER && is_general_register(operand->reg) &&
      register_constant_known[operand->reg]) {
    *value = register_constants[operand->reg];
    return true;
  }
  return false;
}

/* Evaluates target integer operations whose 32-bit behavior is independent
 * of traps, floating-point state, and source-language undefined behavior. */
static bool fold_integer_operation(VirconIrOpcode opcode, uint32_t left, uint32_t right, uint32_t *result,
                                   bool *comparison) {
  *comparison = false;
  switch (opcode) {
  case VIRCON_IR_OPCODE_IADD:
    *result = left + right;
    return true;
  case VIRCON_IR_OPCODE_ISUB:
    *result = left - right;
    return true;
  case VIRCON_IR_OPCODE_IMUL:
    *result = left * right;
    return true;
  case VIRCON_IR_OPCODE_AND:
    *result = left & right;
    return true;
  case VIRCON_IR_OPCODE_OR:
    *result = left | right;
    return true;
  case VIRCON_IR_OPCODE_XOR:
    *result = left ^ right;
    return true;
  case VIRCON_IR_OPCODE_IEQ:
    *result = left == right;
    *comparison = true;
    return true;
  case VIRCON_IR_OPCODE_INE:
    *result = left != right;
    *comparison = true;
    return true;
  case VIRCON_IR_OPCODE_ILT:
    *result = signed_word(left) < signed_word(right);
    *comparison = true;
    return true;
  case VIRCON_IR_OPCODE_ILE:
    *result = signed_word(left) <= signed_word(right);
    *comparison = true;
    return true;
  case VIRCON_IR_OPCODE_IGT:
    *result = signed_word(left) > signed_word(right);
    *comparison = true;
    return true;
  case VIRCON_IR_OPCODE_IGE:
    *result = signed_word(left) >= signed_word(right);
    *comparison = true;
    return true;
  default:
    return false;
  }
}

/* Replaces one folded operation with a typed constant move. */
static void rewrite_as_constant_move(VirconIrNode *node, uint32_t value, bool comparison) {
  VirconIrOperand *source = &node->operands[1];
  free(source->symbol);
  memset(source, 0, sizeof(*source));
  source->kind = VIRCON_IR_OPERAND_IMMEDIATE;
  source->immediate = value;
  source->integer_format = comparison ? VIRCON_IR_INTEGER_UNSIGNED_DECIMAL : VIRCON_IR_INTEGER_HEXADECIMAL;
  source->hexadecimal_digits = comparison ? 0 : 8;
  node->opcode = VIRCON_IR_OPCODE_MOV;
}

/* One word in proven linear RAM. The base is a symbolic register VALUE,
 * so reusing a hardware register for another pointer cannot reuse stale data. */
typedef struct LinearWordFact {
  uint64_t base, value;
  int32_t displacement;
  bool constant_known;
  uint32_t constant;
} LinearWordFact;

/* Only operands explicitly annotated by lowering may bypass frame-store
 * invalidation. Absolute and arbitrary indirect stores remain alias barriers. */
static bool linear_word_operand(const VirconIrOperand *operand) {
  return operand->kind == VIRCON_IR_OPERAND_MEMORY_REGISTER && operand->is_linear_memory &&
         is_general_register(operand->reg);
}

static LinearWordFact *linear_word_fact(LinearWordFact *facts, size_t *count,
                                        uint64_t base, int32_t displacement) {
  for (size_t i = 0; i < *count; ++i)
    if (facts[i].base == base && facts[i].displacement == displacement)
      return &facts[i];
  if (*count == 16)
    *count = 0;
  facts[*count] = (LinearWordFact){.base = base, .displacement = displacement};
  return &facts[(*count)++];
}

/* Simplifies frame copies and constant integer expressions that are provably
 * local to one straight-line region. Labels and calls deliberately end the
 * region; this pass is not a register allocator and never carries facts across
 * a control-flow join. */
void vircon_ir_optimize_local(VirconIrProgram *program) {
  uint64_t register_values[VIRCON_IR_REGISTER_BP + 1] = {0};
  bool register_constant_known[VIRCON_IR_REGISTER_BP + 1] = {0};
  uint32_t register_constants[VIRCON_IR_REGISTER_BP + 1] = {0};
  FrameValueFact frame_values[128] = {{0}};
  size_t frame_value_count = 0;
  LinearWordFact linear_words[16] = {{0}};
  size_t linear_word_count = 0;
  uint64_t next_value = 1;
  size_t read_index, write_index = 0;

  for (read_index = 0; read_index < program->count; ++read_index) {
    VirconIrNode *node = &program->nodes[read_index];
    bool remove = false;

    if (node->kind != VIRCON_IR_NODE_INSTRUCTION) {
      linear_word_count = 0;
      clear_value_facts(register_values, register_constant_known, &frame_value_count);
    } else if (node->operand_count == 2 && node->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
               is_general_register(node->operands[0].reg) &&
               register_constant_known[node->operands[0].reg]) {
      VirconIrRegister destination_reg = node->operands[0].reg;
      uint32_t right, result;
      bool comparison;

      if (constant_operand_value(&node->operands[1], register_constant_known, register_constants, &right) &&
          fold_integer_operation(node->opcode, register_constants[destination_reg], right, &result,
                                 &comparison)) {
        VirconIrNode *previous = write_index == 0 ? NULL : &program->nodes[write_index - 1];
        rewrite_as_constant_move(node, result, comparison);

        /* The common lowering shape materializes a constant immediately before
         * mutating it. Replace that pair with one move instead of retaining a
         * dead initial value. */
        if (previous != NULL && previous->kind == VIRCON_IR_NODE_INSTRUCTION &&
            previous->opcode == VIRCON_IR_OPCODE_MOV && previous->operand_count == 2 &&
            previous->comment == NULL && previous->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
            previous->operands[0].reg == destination_reg) {
          dispose_node(previous);
          --write_index;
          register_values[destination_reg] = 0;
          register_constant_known[destination_reg] = false;
        }
      }
    }

    if (node->kind != VIRCON_IR_NODE_INSTRUCTION) {
      /* The control-flow boundary above has already invalidated all facts. */
    } else if (node->opcode == VIRCON_IR_OPCODE_MOV && node->operand_count == 2) {
      VirconIrOperand *destination = &node->operands[0];
      VirconIrOperand *source = &node->operands[1];
      int32_t slot;

      if (destination->kind == VIRCON_IR_OPERAND_REGISTER && linear_word_operand(source)) {
        VirconIrRegister reg = destination->reg, base_reg = source->reg, forwarding_reg;
        if (register_values[base_reg] == 0)
          register_values[base_reg] = next_value++;
        LinearWordFact *fact = linear_word_fact(linear_words, &linear_word_count,
            register_values[base_reg], source->has_displacement ? source->displacement : 0);
        if (fact->value == 0)
          fact->value = next_value++;
        if (register_values[reg] == fact->value)
          remove = true;
        else if (find_register_holding_value(register_values, fact->value, reg, &forwarding_reg)) {
          memset(source, 0, sizeof(*source));
          source->kind = VIRCON_IR_OPERAND_REGISTER;
          source->reg = forwarding_reg;
        }
        register_values[reg] = fact->value;
        register_constant_known[reg] = fact->constant_known;
        register_constants[reg] = fact->constant;
      } else if (linear_word_operand(destination) && source->kind == VIRCON_IR_OPERAND_REGISTER) {
        VirconIrRegister reg = source->reg, base_reg = destination->reg;
        if (register_values[base_reg] == 0)
          register_values[base_reg] = next_value++;
        uint64_t base = register_values[base_reg];
        /* Different symbolic bases might name the same word. Only distinct
         * word displacements from the SAME base are known disjoint. */
        size_t kept = 0;
        for (size_t i = 0; i < linear_word_count; ++i)
          if (linear_words[i].base == base)
            linear_words[kept++] = linear_words[i];
        linear_word_count = kept;
        LinearWordFact *fact = linear_word_fact(linear_words, &linear_word_count, base,
            destination->has_displacement ? destination->displacement : 0);
        if (register_values[reg] == 0)
          register_values[reg] = next_value++;
        fact->value = register_values[reg];
        fact->constant_known = register_constant_known[reg];
        fact->constant = register_constants[reg];
      } else if (destination->kind == VIRCON_IR_OPERAND_REGISTER && frame_slot_operand(source, &slot)) {
        VirconIrRegister reg = destination->reg;
        FrameValueFact *fact = frame_value_fact(frame_values, &frame_value_count, slot);
        VirconIrRegister forwarding_reg;
        if (fact == NULL) {
          frame_value_count = 0;
          fact = frame_value_fact(frame_values, &frame_value_count, slot);
        }
        if (fact->value == 0)
          fact->value = next_value++;
        if (register_values[reg] == fact->value)
          remove = true;
        else {
          /* A just-stored frame value is often reloaded only to feed the next
           * expression. Forward the still-live source register instead of
           * performing an unnecessary BP-relative load. This is confined to
           * tracked compiler frame words and cannot cross a cleared fact
           * boundary such as a call, branch, or unknown memory store. */
          if (find_register_holding_value(register_values, fact->value, reg, &forwarding_reg)) {
            memset(source, 0, sizeof(*source));
            source->kind = VIRCON_IR_OPERAND_REGISTER;
            source->reg = forwarding_reg;
          }
          register_values[reg] = fact->value;
        }
        register_constant_known[reg] = is_general_register(reg) && fact->constant_known;
        register_constants[reg] = fact->constant;
      } else if (frame_slot_operand(destination, &slot) && source->kind == VIRCON_IR_OPERAND_REGISTER) {
        VirconIrRegister reg = source->reg;
        FrameValueFact *fact = frame_value_fact(frame_values, &frame_value_count, slot);
        if (fact == NULL) {
          frame_value_count = 0;
          fact = frame_value_fact(frame_values, &frame_value_count, slot);
        }
        if (register_values[reg] == 0)
          register_values[reg] = next_value++;
        if (fact->value == register_values[reg])
          remove = true;
        else
          fact->value = register_values[reg];
        fact->constant_known = register_constant_known[reg];
        fact->constant = register_constants[reg];
      } else if (destination->kind == VIRCON_IR_OPERAND_REGISTER && source->kind == VIRCON_IR_OPERAND_REGISTER) {
        VirconIrRegister destination_reg = destination->reg;
        VirconIrRegister source_reg = source->reg;
        if (destination_reg == source_reg ||
            (register_values[destination_reg] != 0 &&
             register_values[destination_reg] == register_values[source_reg]))
          remove = true;
        else {
          if (register_values[source_reg] == 0)
            register_values[source_reg] = next_value++;
          register_values[destination_reg] = register_values[source_reg];
        }
        register_constant_known[destination_reg] = is_general_register(destination_reg) &&
                                                   is_general_register(source_reg) &&
                                                   register_constant_known[source_reg];
        register_constants[destination_reg] = register_constants[source_reg];
      } else if (destination->kind == VIRCON_IR_OPERAND_REGISTER &&
                 source->kind == VIRCON_IR_OPERAND_IMMEDIATE) {
        if (register_constant_known[destination->reg] && register_constants[destination->reg] == source->immediate)
          remove = true;
        else
          register_values[destination->reg] = next_value++;
        register_constant_known[destination->reg] = is_general_register(destination->reg);
        register_constants[destination->reg] = source->immediate;
      } else if (destination->kind == VIRCON_IR_OPERAND_REGISTER) {
        register_values[destination->reg] = next_value++;
        register_constant_known[destination->reg] = false;
      } else if (destination->kind == VIRCON_IR_OPERAND_MEMORY_REGISTER ||
                 destination->kind == VIRCON_IR_OPERAND_MEMORY_ABSOLUTE) {
        /* An indirect store could alias a compiler frame word. */
        clear_frame_value_facts(&frame_value_count);
        if (destination->kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
            destination->reg != VIRCON_IR_REGISTER_SP)
          linear_word_count = 0;
      }
    } else {
      if (node->operand_count != 0 && node->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
          opcode_writes_first_register(node->opcode)) {
        register_values[node->operands[0].reg] = next_value++;
        register_constant_known[node->operands[0].reg] = false;
      }
      if (node->opcode == VIRCON_IR_OPCODE_SETS) {
        linear_word_count = 0;
        clear_value_facts(register_values, register_constant_known, &frame_value_count);
      }
      if (node->opcode == VIRCON_IR_OPCODE_CALL || node->opcode == VIRCON_IR_OPCODE_JMP ||
          node->opcode == VIRCON_IR_OPCODE_RET || node->opcode == VIRCON_IR_OPCODE_HLT) {
        linear_word_count = 0;
        clear_value_facts(register_values, register_constant_known, &frame_value_count);
      }
    }

    if (remove) {
      dispose_node(node);
      continue;
    }
    if (write_index != read_index) {
      program->nodes[write_index] = *node;
      memset(node, 0, sizeof(*node));
    }
    ++write_index;
  }
  program->count = write_index;
}

/* A compact bit set used by the frame-slot liveness pass. The pass is kept
 * independent of Wasm and only reasons about compiler-owned BP-relative words. */

typedef struct FrameLivenessSet {
  uint64_t *words;
} FrameLivenessSet;

/* One named target in the V32 IR, sorted by name for CFG lookup. */
typedef struct IrLabelEntry {
  const char *name;
  size_t index;
} IrLabelEntry;

/* Sets one slot bit in a fixed-width liveness set. */
static void frame_liveness_set(FrameLivenessSet set, size_t index) {
  set.words[index / 64u] |= UINT64_C(1) << (index % 64u);
}

/* Returns whether one slot bit is present in a liveness set. */
static bool frame_liveness_contains(FrameLivenessSet set, size_t index) {
  return (set.words[index / 64u] & (UINT64_C(1) << (index % 64u))) != 0;
}

/* Unions one liveness set into another and reports whether it changed. */
static bool frame_liveness_union(FrameLivenessSet destination, FrameLivenessSet source, size_t word_count) {
  bool changed = false;
  size_t index;
  for (index = 0; index < word_count; ++index) {
    uint64_t before = destination.words[index];
    destination.words[index] |= source.words[index];
    changed |= before != destination.words[index];
  }
  return changed;
}

/* Finds one BP-relative word in the liveness slot table. */
static bool find_frame_liveness_slot(const int32_t *slots, size_t slot_count, int32_t slot, size_t *index) {
  size_t cursor;
  for (cursor = 0; cursor < slot_count; ++cursor)
    if (slots[cursor] == slot) {
      *index = cursor;
      return true;
    }
  return false;
}

/* Orders label entries so branch targets can be resolved without repeatedly
 * scanning a potentially very large generated program. */
static int compare_ir_labels(const void *left, const void *right) {
  const IrLabelEntry *left_label = left;
  const IrLabelEntry *right_label = right;
  return strcmp(left_label->name, right_label->name);
}

/* Finds a named label node used as a branch target. */
static bool find_ir_label(const IrLabelEntry *labels, size_t label_count, const char *name, size_t *index) {
  size_t first = 0, count = label_count;
  if (name == NULL)
    return false;
  while (count != 0) {
    size_t step = count / 2;
    size_t cursor = first + step;
    int comparison = strcmp(name, labels[cursor].name);
    if (comparison == 0) {
      *index = labels[cursor].index;
      return true;
    }
    if (comparison > 0) {
      first = cursor + 1;
      count -= step + 1;
    } else {
      count = step;
    }
  }
  return false;
}

static size_t instruction_arity(VirconIrOpcode opcode) {
  switch (opcode) {
  case VIRCON_IR_OPCODE_RET: case VIRCON_IR_OPCODE_HLT: case VIRCON_IR_OPCODE_WAIT:
  case VIRCON_IR_OPCODE_SETS:
    return 0;
  case VIRCON_IR_OPCODE_PUSH: case VIRCON_IR_OPCODE_POP: case VIRCON_IR_OPCODE_CALL:
  case VIRCON_IR_OPCODE_JMP: case VIRCON_IR_OPCODE_CIF: case VIRCON_IR_OPCODE_CFI:
  case VIRCON_IR_OPCODE_FSGN: case VIRCON_IR_OPCODE_FABS: case VIRCON_IR_OPCODE_FLR:
  case VIRCON_IR_OPCODE_CEIL: case VIRCON_IR_OPCODE_ROUND: case VIRCON_IR_OPCODE_SIN:
  case VIRCON_IR_OPCODE_ACOS: case VIRCON_IR_OPCODE_LOG: case VIRCON_IR_OPCODE_IABS:
    return 1;
  default:
    return 2;
  }
}

bool vircon_ir_check(const VirconIrProgram *program, const char *stage, Diagnostics *diagnostics) {
  size_t label_count = 0, index = 0;
  const char *problem;
  bool debug_function_open = false;
  IrLabelEntry *labels = calloc(program->count ? program->count : 1, sizeof(*labels));
  if (labels == NULL) {
    diagnostics_error(diagnostics, "out of memory checking IR after %s", stage);
    return false;
  }
  for (; index < program->count; ++index) {
    const VirconIrNode *node = &program->nodes[index];
    if (node->kind == VIRCON_IR_NODE_LABEL) {
      if (node->name == NULL || *node->name == '\0') {
        problem = "empty label";
        goto invalid;
      }
      labels[label_count++] = (IrLabelEntry){.name = node->name, .index = index};
    }
  }
  qsort(labels, label_count, sizeof(*labels), compare_ir_labels);
  for (size_t i = 1; i < label_count; ++i) {
    if (strcmp(labels[i - 1].name, labels[i].name) == 0) {
      index = labels[i].index;
      problem = "duplicate label";
      goto invalid;
    }
  }
  for (index = 0; index < program->count; ++index) {
    const VirconIrNode *node = &program->nodes[index];
    size_t target;
    if ((node->debug_function_entry &&
         (debug_function_open || node->kind != VIRCON_IR_NODE_LABEL || strncmp(node->name, "__function_", 11) != 0)) ||
        (node->debug_function_end &&
         (!debug_function_open || node->kind != VIRCON_IR_NODE_INSTRUCTION || node->opcode != VIRCON_IR_OPCODE_RET)) ||
        (node->debug_file != NULL &&
         ((!node->debug_function_entry && (!debug_function_open || node->kind != VIRCON_IR_NODE_INSTRUCTION)) ||
          node->debug_line == 0)) ||
        (node->debug_file == NULL && (node->debug_line != 0 || node->debug_column != 0))) {
      problem = "invalid debug function metadata";
      goto invalid;
    }
    if (node->debug_function_entry)
      debug_function_open = true;
    if (node->debug_function_end)
      debug_function_open = false;
    if (node->debug_home_count > VIRCON_IR_FRAME_SLOT_LIMIT ||
        (node->kind == VIRCON_IR_NODE_LABEL && node->debug_home_count > VIRCON_IR_LOOP_HOME_LIMIT) ||
        (node->debug_homes == NULL) != (node->debug_home_count == 0) ||
        (node->debug_home_count != 0 && (!debug_function_open || node->kind == VIRCON_IR_NODE_POINTER))) {
      problem = "invalid debug home metadata";
      goto invalid;
    }
    for (size_t i = 0; i < node->debug_home_count; ++i) {
      const VirconIrDebugHome *home = &node->debug_homes[i];
      if (home->slot == 0 || home->reg < VIRCON_IR_DEBUG_FRAME_SLOT || home->reg > VIRCON_IR_REGISTER_R13) {
        problem = "invalid debug home location";
        goto invalid;
      }
    }
    if (node->kind == VIRCON_IR_NODE_LABEL)
      continue;
    if (node->kind == VIRCON_IR_NODE_POINTER) {
      if (find_ir_label(labels, label_count, node->name, &target))
        continue;
      problem = "unresolved pointer target";
      goto invalid;
    }
    if (node->kind != VIRCON_IR_NODE_INSTRUCTION ||
        (unsigned)node->opcode >= VIRCON_IR_OPCODE_COUNT ||
        node->operand_count != instruction_arity(node->opcode)) {
      problem = "invalid instruction or operand count";
      goto invalid;
    }
    if (node->frame_reservation &&
        (node->opcode != VIRCON_IR_OPCODE_ISUB || node->operands[0].kind != VIRCON_IR_OPERAND_REGISTER ||
         node->operands[0].reg != VIRCON_IR_REGISTER_SP || node->operands[1].kind != VIRCON_IR_OPERAND_IMMEDIATE ||
         (uint64_t)node->frame_local_words + node->frame_outgoing_words > node->operands[1].immediate)) {
      problem = "invalid frame reservation metadata";
      goto invalid;
    }
    if (node->frame_zero_words != 0 && node->opcode != VIRCON_IR_OPCODE_SETS) {
      problem = "frame zeroing metadata on an instruction other than SETS";
      goto invalid;
    }
    for (size_t i = 0; i < node->operand_count; ++i) {
      const VirconIrOperand *operand = &node->operands[i];
      bool memory_register = operand->kind == VIRCON_IR_OPERAND_MEMORY_REGISTER;
      if ((unsigned)operand->kind > VIRCON_IR_OPERAND_MEMORY_ABSOLUTE ||
          ((memory_register || operand->kind == VIRCON_IR_OPERAND_REGISTER) &&
           (unsigned)operand->reg > VIRCON_IR_REGISTER_BP) ||
          (operand->is_linear_memory && !memory_register &&
           operand->kind != VIRCON_IR_OPERAND_MEMORY_ABSOLUTE)) {
        problem = "invalid operand or memory metadata";
        goto invalid;
      }
      if (operand->kind == VIRCON_IR_OPERAND_SYMBOL &&
          (operand->symbol == NULL || *operand->symbol == '\0' ||
           (node->opcode != VIRCON_IR_OPCODE_IN && node->opcode != VIRCON_IR_OPCODE_OUT &&
            !find_ir_label(labels, label_count, operand->symbol, &target)))) {
        problem = "unresolved instruction symbol";
        goto invalid;
      }
    }
  }
  if (debug_function_open) {
    problem = "unterminated debug function";
    goto invalid;
  }
  free(labels);
  return true;

invalid:
  diagnostics_error(diagnostics, "invalid IR after %s at node %zu: %s", stage, index, problem);
  free(labels);
  return false;
}

/* Records BP-relative reads and writes for one instruction. Unknown memory
 * operations are conservatively treated as reads, so they cannot make a dead
 * store disappear. */
static bool collect_frame_liveness_use_def(const VirconIrNode *node, const int32_t *slots, size_t slot_count,
                                           FrameLivenessSet use, FrameLivenessSet definition) {
  size_t operand_index, slot_index;
  if (node->kind != VIRCON_IR_NODE_INSTRUCTION)
    return true;
  for (operand_index = 0; operand_index < node->operand_count; ++operand_index) {
    const VirconIrOperand *operand = &node->operands[operand_index];
    if (operand->kind != VIRCON_IR_OPERAND_MEMORY_REGISTER || operand->reg != VIRCON_IR_REGISTER_BP)
      continue;
    if (!find_frame_liveness_slot(slots, slot_count,
                                  operand->has_displacement ? operand->displacement : 0, &slot_index))
      return false;
    if (node->opcode == VIRCON_IR_OPCODE_MOV && operand_index == 0)
      frame_liveness_set(definition, slot_index);
    else
      frame_liveness_set(use, slot_index);
  }
  return true;
}

/* Adds one CFG successor while rejecting malformed branch targets. */
static bool add_ir_successor(const VirconIrProgram *program, const VirconIrNode *node, size_t successor,
                             size_t *successors, size_t *count) {
  if (successor >= program->count || *count == 2)
    return false;
  successors[(*count)++] = successor;
  (void)node;
  return true;
}

/* Computes the at-most-two successors of one structured V32 instruction.
 * An indirect JMP has unknown successors within its function; callers must
 * conservatively make every frame word live at that instruction. */
static bool ir_successors(const VirconIrProgram *program, const IrLabelEntry *labels, size_t label_count,
                          size_t index, size_t *successors, size_t *count, bool *unknown_successors) {
  const VirconIrNode *node = &program->nodes[index];
  size_t target_operand;
  size_t target;
  *count = 0;
  *unknown_successors = false;
  if (node->kind != VIRCON_IR_NODE_INSTRUCTION) {
    return index + 1 == program->count || add_ir_successor(program, node, index + 1, successors, count);
  }
  if (node->opcode == VIRCON_IR_OPCODE_RET || node->opcode == VIRCON_IR_OPCODE_HLT)
    return true;
  if (node->opcode == VIRCON_IR_OPCODE_JMP || node->opcode == VIRCON_IR_OPCODE_JT ||
      node->opcode == VIRCON_IR_OPCODE_JF) {
    target_operand = node->opcode == VIRCON_IR_OPCODE_JMP ? 0 : 1;
    if (node->operand_count <= target_operand)
      return false;
    if (node->operands[target_operand].kind != VIRCON_IR_OPERAND_SYMBOL) {
      if (node->opcode != VIRCON_IR_OPCODE_JMP)
        return false;
      *unknown_successors = true;
      return true;
    }
    if (!find_ir_label(labels, label_count, node->operands[target_operand].symbol, &target) ||
        !add_ir_successor(program, node, target, successors, count))
      return false;
    if ((node->opcode == VIRCON_IR_OPCODE_JT || node->opcode == VIRCON_IR_OPCODE_JF) &&
        index + 1 < program->count && !add_ir_successor(program, node, index + 1, successors, count))
      return false;
    return true;
  }
  return index + 1 == program->count || add_ir_successor(program, node, index + 1, successors, count);
}

/* Shared CFG for analyses over the selected target instructions. Calls have a
 * fallthrough edge and an independent callee entry; no caller facts enter a
 * callee. Unknown indirect targets are additional empty-fact entry points. */
typedef struct IrCfg {
  size_t count;
  size_t (*successors)[2];
  size_t *successor_counts, *predecessor_offsets, *predecessors;
  bool *roots;
  IrLabelEntry *labels;
  size_t label_count;
} IrCfg;

static void dispose_ir_cfg(IrCfg *cfg) {
  free(cfg->successors);
  free(cfg->successor_counts);
  free(cfg->predecessor_offsets);
  free(cfg->predecessors);
  free(cfg->roots);
  free(cfg->labels);
  memset(cfg, 0, sizeof(*cfg));
}

/* A bounded analysis may decline on allocation failure or malformed IR. No
 * program mutation takes place until its complete analysis has succeeded. */
static bool build_ir_cfg(const VirconIrProgram *program, IrCfg *cfg) {
  IrLabelEntry *labels = NULL;
  size_t *cursors = NULL;
  size_t count = program->count, label_count = 0, label_index = 0;
  bool indirect = false, success = false;
  memset(cfg, 0, sizeof(*cfg));
  if (count == 0 || count > SIZE_MAX / (2 * sizeof(size_t)))
    return false;
  cfg->count = count;
  cfg->successors = calloc(count, sizeof(*cfg->successors));
  cfg->successor_counts = calloc(count, sizeof(size_t));
  cfg->predecessor_offsets = calloc(count + 1, sizeof(size_t));
  cfg->predecessors = calloc(2 * count, sizeof(size_t));
  cfg->roots = calloc(count, sizeof(bool));
  cursors = calloc(count, sizeof(size_t));
  for (size_t i = 0; i < count; ++i)
    label_count += program->nodes[i].kind == VIRCON_IR_NODE_LABEL;
  labels = calloc(label_count == 0 ? 1 : label_count, sizeof(*labels));
  if (cfg->successors == NULL || cfg->successor_counts == NULL || cfg->predecessor_offsets == NULL ||
      cfg->predecessors == NULL || cfg->roots == NULL || cursors == NULL || labels == NULL)
    goto done;
  for (size_t i = 0; i < count; ++i)
    if (program->nodes[i].kind == VIRCON_IR_NODE_LABEL)
      labels[label_index++] = (IrLabelEntry){.name = program->nodes[i].name, .index = i};
  qsort(labels, label_count, sizeof(*labels), compare_ir_labels);
  cfg->roots[0] = true;
  for (size_t i = 0; i < count; ++i) {
    const VirconIrNode *node = &program->nodes[i];
    bool unknown;
    if (!ir_successors(program, labels, label_count, i, cfg->successors[i],
                        &cfg->successor_counts[i], &unknown))
      goto done;
    indirect |= unknown;
    for (size_t j = 0; j < cfg->successor_counts[i]; ++j)
      ++cfg->predecessor_offsets[cfg->successors[i][j] + 1];
    if (node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_CALL &&
        node->operand_count == 1 && node->operands[0].kind == VIRCON_IR_OPERAND_SYMBOL) {
      size_t target;
      if (find_ir_label(labels, label_count, node->operands[0].symbol, &target))
        cfg->roots[target] = true;
    } else if (node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_CALL) {
      indirect = true;
    }
  }
  for (size_t i = 0; i < count; ++i) {
    cfg->predecessor_offsets[i + 1] += cfg->predecessor_offsets[i];
    cursors[i] = cfg->predecessor_offsets[i];
  }
  for (size_t i = 0; i < count; ++i)
    for (size_t j = 0; j < cfg->successor_counts[i]; ++j) {
      size_t target = cfg->successors[i][j];
      cfg->predecessors[cursors[target]++] = i;
    }
  for (size_t i = 0; i < count; ++i) {
    if (cfg->predecessor_offsets[i] == cfg->predecessor_offsets[i + 1])
      cfg->roots[i] = true;
    /* The selected IR permits arbitrary indirect code addresses. Until its
     * target set is explicit, every label is a possible empty-fact entry. */
    if (indirect && program->nodes[i].kind == VIRCON_IR_NODE_LABEL)
      cfg->roots[i] = true;
  }
  cfg->labels = labels;
  cfg->label_count = label_count;
  labels = NULL;
  success = true;
done:
  free(labels);
  free(cursors);
  if (!success)
    dispose_ir_cfg(cfg);
  return success;
}

#define CFG_MEMORY_WORD_LIMIT 128u
/* Each entry denotes a word relative to the CURRENT value of its base
 * register. Its state is the set of registers equal to that word. This
 * relational representation permits a phi-like merge: incoming numeric
 * values may differ, provided each predecessor establishes the same equality. */
typedef struct CfgMemoryWord {
  VirconIrRegister base;
  int32_t displacement;
} CfgMemoryWord;

static size_t cfg_memory_word(const CfgMemoryWord *words, size_t count, const VirconIrOperand *operand) {
  if (!linear_word_operand(operand))
    return SIZE_MAX;
  int32_t displacement = operand->has_displacement ? operand->displacement : 0;
  for (size_t i = 0; i < count; ++i)
    if (words[i].base == operand->reg && words[i].displacement == displacement)
      return i;
  return SIZE_MAX;
}

static void cfg_memory_kill_register(const CfgMemoryWord *words, size_t count, uint32_t *facts,
                                      VirconIrRegister reg) {
  for (size_t i = 0; i < count; ++i)
    facts[i] = words[i].base == reg ? 0 : facts[i] & ~(UINT32_C(1) << reg);
}

/* Transfer original instructions, including loads that will subsequently be
 * replaced. All replacements are equivalent under the converged input facts. */
static void cfg_memory_transfer(const VirconIrNode *node, const CfgMemoryWord *words,
                                 size_t count, uint32_t *facts) {
  if (node->kind != VIRCON_IR_NODE_INSTRUCTION)
    return;
  if (node->opcode == VIRCON_IR_OPCODE_CALL || node->opcode == VIRCON_IR_OPCODE_SETS) {
    memset(facts, 0, count * sizeof(*facts));
    return;
  }
  if (node->opcode == VIRCON_IR_OPCODE_MOV && node->operand_count == 2) {
    const VirconIrOperand *destination = &node->operands[0], *source = &node->operands[1];
    size_t word = cfg_memory_word(words, count, source);
    if (destination->kind == VIRCON_IR_OPERAND_REGISTER) {
      uint32_t source_bit = source->kind == VIRCON_IR_OPERAND_REGISTER
          ? UINT32_C(1) << source->reg : 0;
      bool copies[CFG_MEMORY_WORD_LIMIT];
      for (size_t i = 0; i < count; ++i)
        copies[i] = (facts[i] & source_bit) != 0;
      cfg_memory_kill_register(words, count, facts, destination->reg);
      for (size_t i = 0; i < count; ++i)
        if ((copies[i] || i == word) && words[i].base != destination->reg)
          facts[i] |= UINT32_C(1) << destination->reg;
      return;
    }
    word = cfg_memory_word(words, count, destination);
    if (word != SIZE_MAX) {
      for (size_t i = 0; i < count; ++i)
        if (words[i].base != destination->reg)
          facts[i] = 0;
      facts[word] = source->kind == VIRCON_IR_OPERAND_REGISTER
          ? UINT32_C(1) << source->reg : 0;
    } else if (destination->kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
               (destination->reg != VIRCON_IR_REGISTER_BP && destination->reg != VIRCON_IR_REGISTER_SP)) {
      memset(facts, 0, count * sizeof(*facts));
    }
  } else if (node->operand_count != 0 && node->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
             opcode_writes_first_register(node->opcode)) {
    cfg_memory_kill_register(words, count, facts, node->operands[0].reg);
  }
}

/* Available memory/register equalities are intersected over every predecessor.
 * Backedges participate in the same fixed point; a proof from only one arm or
 * only a previous iteration cannot remove a load. No trapping check is moved. */
size_t vircon_ir_forward_memory(VirconIrProgram *program) {
  CfgMemoryWord words[CFG_MEMORY_WORD_LIMIT];
  size_t word_count = 0, count = program->count;
  size_t forwarded = 0;
  IrCfg cfg = {0};
  uint32_t *inputs = NULL, *outputs = NULL;
  bool *reached = NULL, changed;
  for (size_t i = 0; i < count; ++i) {
    const VirconIrNode *node = &program->nodes[i];
    for (size_t j = 0; j < node->operand_count; ++j) {
      const VirconIrOperand *operand = &node->operands[j];
      if (linear_word_operand(operand) && cfg_memory_word(words, word_count, operand) == SIZE_MAX) {
        if (word_count == CFG_MEMORY_WORD_LIMIT)
          return 0;
        words[word_count++] = (CfgMemoryWord){.base = operand->reg,
            .displacement = operand->has_displacement ? operand->displacement : 0};
      }
    }
  }
  /* Cap this optional analysis at 64 MiB for the two state matrices. */
  if (word_count == 0 || count > (32u * 1024u * 1024u) / sizeof(uint32_t) / word_count ||
      !build_ir_cfg(program, &cfg))
    return 0;
  inputs = calloc(count * word_count, sizeof(*inputs));
  outputs = calloc(count * word_count, sizeof(*outputs));
  reached = calloc(count, sizeof(bool));
  if (inputs == NULL || outputs == NULL || reached == NULL)
    goto done;
  do {
    changed = false;
    for (size_t i = 0; i < count; ++i) {
      uint32_t merged[CFG_MEMORY_WORD_LIMIT] = {0}, result[CFG_MEMORY_WORD_LIMIT];
      bool incoming = cfg.roots[i];
      for (size_t edge = cfg.predecessor_offsets[i]; edge < cfg.predecessor_offsets[i + 1]; ++edge) {
        size_t predecessor = cfg.predecessors[edge];
        if (!reached[predecessor])
          continue;
        for (size_t word = 0; word < word_count; ++word)
          merged[word] = incoming ? merged[word] & outputs[predecessor * word_count + word]
                                  : outputs[predecessor * word_count + word];
        incoming = true;
      }
      if (!incoming)
        continue;
      memcpy(result, merged, word_count * sizeof(uint32_t));
      cfg_memory_transfer(&program->nodes[i], words, word_count, result);
      changed |= !reached[i] || memcmp(outputs + i * word_count, result, word_count * sizeof(uint32_t)) != 0;
      reached[i] = true;
      memcpy(inputs + i * word_count, merged, word_count * sizeof(uint32_t));
      memcpy(outputs + i * word_count, result, word_count * sizeof(uint32_t));
    }
  } while (changed);
  for (size_t i = 0; i < count; ++i) {
    VirconIrNode *node = &program->nodes[i];
    if (!reached[i] || node->kind != VIRCON_IR_NODE_INSTRUCTION || node->opcode != VIRCON_IR_OPCODE_MOV ||
        node->operand_count != 2 || node->operands[0].kind != VIRCON_IR_OPERAND_REGISTER)
      continue;
    size_t word = cfg_memory_word(words, word_count, &node->operands[1]);
    if (word == SIZE_MAX)
      continue;
    uint32_t registers = inputs[i * word_count + word] & 0xFFFFu;
    if (registers != 0) {
      VirconIrRegister reg = VIRCON_IR_REGISTER_R0;
      while ((registers & (UINT32_C(1) << reg)) == 0)
        ++reg;
      memset(&node->operands[1], 0, sizeof(node->operands[1]));
      node->operands[1].kind = VIRCON_IR_OPERAND_REGISTER;
      node->operands[1].reg = reg;
      ++forwarded;
    }
  }
done:
  free(inputs);
  free(outputs);
  free(reached);
  dispose_ir_cfg(&cfg);
  return forwarded;
}

/* Removes stores whose frame word is not live after the store. Liveness is
 * solved over the generated control-flow graph, so stores needed by a branch
 * target or a later function path remain intact. If the IR is malformed or a
 * slot table would be too large, this optimization simply declines to act. */
void vircon_ir_eliminate_dead_frame_stores(VirconIrProgram *program) {
  int32_t slots[VIRCON_IR_FRAME_SLOT_LIMIT];
  size_t slot_count = 0, word_count, liveness_word_count, node_count = program->count;
  size_t index, operand_index, label_count = 0, label_index = 0;
  uint64_t *uses = NULL, *definitions = NULL, *live_ins = NULL, *live_outs = NULL;
  IrLabelEntry *labels = NULL;
  bool changed, valid = true;

  for (index = 0; index < node_count && valid; ++index) {
    const VirconIrNode *node = &program->nodes[index];
    if (node->kind == VIRCON_IR_NODE_LABEL)
      ++label_count;
    if (node->kind != VIRCON_IR_NODE_INSTRUCTION)
      continue;
    for (operand_index = 0; operand_index < node->operand_count; ++operand_index) {
      const VirconIrOperand *operand = &node->operands[operand_index];
      int32_t slot;
      size_t slot_index;
      if (operand->kind != VIRCON_IR_OPERAND_MEMORY_REGISTER || operand->reg != VIRCON_IR_REGISTER_BP)
        continue;
      slot = operand->has_displacement ? operand->displacement : 0;
      if (!find_frame_liveness_slot(slots, slot_count, slot, &slot_index)) {
        if (slot_count == VIRCON_IR_FRAME_SLOT_LIMIT) {
          valid = false;
          break;
        }
        slots[slot_count++] = slot;
      }
    }
  }
  if (!valid || slot_count == 0)
    return;
  word_count = (slot_count + 63u) / 64u;
  if (node_count > SIZE_MAX / word_count || label_count > SIZE_MAX / sizeof(*labels))
    return;
  liveness_word_count = node_count * word_count;
  uses = calloc(liveness_word_count, sizeof(*uses));
  definitions = calloc(liveness_word_count, sizeof(*definitions));
  live_ins = calloc(liveness_word_count, sizeof(*live_ins));
  live_outs = calloc(liveness_word_count, sizeof(*live_outs));
  labels = label_count == 0 ? NULL : malloc(label_count * sizeof(*labels));
  if (uses == NULL || definitions == NULL || live_ins == NULL || live_outs == NULL ||
      (label_count != 0 && labels == NULL))
    goto done;

  for (index = 0; index < node_count; ++index)
    if (program->nodes[index].kind == VIRCON_IR_NODE_LABEL) {
      labels[label_index].name = program->nodes[index].name;
      labels[label_index].index = index;
      ++label_index;
    }
  if (label_count != 0)
    qsort(labels, label_count, sizeof(*labels), compare_ir_labels);

  for (index = 0; index < node_count; ++index) {
    FrameLivenessSet use = {.words = uses + index * word_count};
    FrameLivenessSet definition = {.words = definitions + index * word_count};
    if (!collect_frame_liveness_use_def(&program->nodes[index], slots, slot_count, use, definition))
      goto done;
  }
  do {
    changed = false;
    for (index = node_count; index != 0; --index) {
      size_t cursor = index - 1, successor_count, successor_index;
      size_t successors[2];
      uint64_t *node_use = uses + cursor * word_count;
      uint64_t *node_definition = definitions + cursor * word_count;
      uint64_t *node_live_in = live_ins + cursor * word_count;
      uint64_t *node_live_out = live_outs + cursor * word_count;
      bool unknown_successors;
      if (!ir_successors(program, labels, label_count, cursor, successors, &successor_count,
                         &unknown_successors))
        goto done;
      memset(node_live_out, unknown_successors ? 0xFF : 0, word_count * sizeof(uint64_t));
      if (!unknown_successors)
        for (successor_index = 0; successor_index < successor_count; ++successor_index) {
          FrameLivenessSet destination = {.words = node_live_out};
          FrameLivenessSet source = {.words = live_ins + successors[successor_index] * word_count};
          frame_liveness_union(destination, source, word_count);
        }
      for (size_t word = 0; word < word_count; ++word) {
        uint64_t new_live_in = (node_live_out[word] & ~node_definition[word]) | node_use[word];
        changed |= node_live_in[word] != new_live_in;
        node_live_in[word] = new_live_in;
      }
    }
  } while (changed);
  {
    size_t write_index = 0;
    for (index = 0; index < node_count; ++index) {
      VirconIrNode *node = &program->nodes[index];
      bool remove = false;
      if (node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_MOV &&
          node->operand_count == 2 && node->operands[0].kind == VIRCON_IR_OPERAND_MEMORY_REGISTER &&
          node->operands[0].reg == VIRCON_IR_REGISTER_BP) {
        size_t slot_index;
        int32_t slot = node->operands[0].has_displacement ? node->operands[0].displacement : 0;
        FrameLivenessSet live_out = {.words = live_outs + index * word_count};
        if (find_frame_liveness_slot(slots, slot_count, slot, &slot_index) &&
            !frame_liveness_contains(live_out, slot_index))
          remove = true;
      }
      if (remove) {
        dispose_node(node);
        continue;
      }
      if (write_index != index) {
        program->nodes[write_index] = *node;
        memset(node, 0, sizeof(*node));
      }
      ++write_index;
    }
    program->count = write_index;
  }
done:
  free(uses);
  free(definitions);
  free(live_ins);
  free(live_outs);
  free(labels);
}

/* Physical register liveness includes implicit ABI effects. R14/R15 are the
 * hardware aliases of BP/SP and are never allocation candidates. */
#define ALLOCATABLE_REGISTERS UINT32_C(0x3FFF)
#define ALL_IR_REGISTERS UINT32_C(0x3FFFF)

static void register_use_def(const VirconIrNode *node, uint32_t *use, uint32_t *definition) {
  *use = *definition = 0;
  if (node->kind != VIRCON_IR_NODE_INSTRUCTION)
    return;
  for (size_t i = 0; i < node->operand_count; ++i) {
    const VirconIrOperand *operand = &node->operands[i];
    if (operand->kind == VIRCON_IR_OPERAND_MEMORY_REGISTER)
      *use |= UINT32_C(1) << operand->reg;
    if (operand->kind != VIRCON_IR_OPERAND_REGISTER)
      continue;
    bool writes = i == 0 && opcode_writes_first_register(node->opcode);
    if (writes)
      *definition |= UINT32_C(1) << operand->reg;
    if (!writes || (node->opcode != VIRCON_IR_OPCODE_MOV && node->opcode != VIRCON_IR_OPCODE_IN &&
                    node->opcode != VIRCON_IR_OPCODE_POP))
      *use |= UINT32_C(1) << operand->reg;
  }
  switch (node->opcode) {
  case VIRCON_IR_OPCODE_CALL:
  case VIRCON_IR_OPCODE_SETS:
    *use = *definition = ALL_IR_REGISTERS;
    break;
  case VIRCON_IR_OPCODE_RET:
    *use |= (UINT32_C(1) << VIRCON_IR_REGISTER_R0) | (UINT32_C(1) << VIRCON_IR_REGISTER_R1) |
            (UINT32_C(1) << VIRCON_IR_REGISTER_SP) |
            (UINT32_C(1) << VIRCON_IR_REGISTER_BP);
    break;
  case VIRCON_IR_OPCODE_PUSH:
  case VIRCON_IR_OPCODE_POP:
    *use |= UINT32_C(1) << VIRCON_IR_REGISTER_SP;
    *definition |= UINT32_C(1) << VIRCON_IR_REGISTER_SP;
    break;
  default:
    break;
  }
}

/* Unannotated indirect accesses may observe native frame storage. Constant
 * addresses in linear RAM, runtime metadata, ROM or device memory cannot name
 * the native stack reserved at the top of RAM. */
static bool scalar_unknown_memory(const VirconIrOperand *operand) {
  if (operand->kind == VIRCON_IR_OPERAND_MEMORY_ABSOLUTE)
    return operand->immediate >= VIRCON_LINEAR_MEMORY_LIMIT && operand->immediate < VIRCON_RAM_WORDS;
  return operand->kind == VIRCON_IR_OPERAND_MEMORY_REGISTER && !operand->is_linear_memory &&
         operand->reg != VIRCON_IR_REGISTER_BP && operand->reg != VIRCON_IR_REGISTER_SP;
}

typedef struct NativeFrame {
  size_t first, end, next;
  struct NativeFrame *parent;
  uint32_t reads, writes;
  bool started, summarized;
} NativeFrame;

typedef struct NativeFrames {
  NativeFrame *items;
  size_t count;
} NativeFrames;

static size_t skip_labels(const VirconIrProgram *program, size_t index) {
  while (index < program->count && program->nodes[index].kind == VIRCON_IR_NODE_LABEL)
    ++index;
  return index;
}

static NativeFrame *direct_callee_frame(const VirconIrProgram *program, const IrCfg *cfg,
                                        const NativeFrames *frames, const VirconIrNode *node) {
  size_t target;
  if (frames == NULL || node->kind != VIRCON_IR_NODE_INSTRUCTION || node->opcode != VIRCON_IR_OPCODE_CALL ||
      node->operand_count != 1 || node->operands[0].kind != VIRCON_IR_OPERAND_SYMBOL ||
      !find_ir_label(cfg->labels, cfg->label_count, node->operands[0].symbol, &target))
    return NULL;
  target = skip_labels(program, target);
  size_t lo = 0, hi = frames->count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (frames->items[mid].first < target)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < frames->count && frames->items[lo].first == target ? &frames->items[lo] : NULL;
}

static void register_use_def_with_callees(const VirconIrProgram *program, const IrCfg *cfg,
                                          const NativeFrames *frames, const VirconIrNode *node,
                                          uint32_t *use, uint32_t *definition) {
  const NativeFrame *callee = direct_callee_frame(program, cfg, frames, node);
  if (callee == NULL || !callee->summarized) {
    register_use_def(node, use, definition);
    return;
  }
  uint32_t sp = UINT32_C(1) << VIRCON_IR_REGISTER_SP;
  *use = callee->reads | sp;
  *definition = callee->writes | sp;
}

/* Publish only local words colored by this frame. Liveness is for the
 * original frame word, so a reused physical register is never reported
 * after its source value dies. */
static bool record_scalar_debug_homes(VirconIrProgram *program, size_t first, size_t end,
                                      const int32_t *slots, const int *colors, size_t slot_count,
                                      uint64_t *live_ins, uint64_t *live_outs, size_t words) {
  size_t anchor = first;
  uint32_t local_words = 0;
  for (; anchor < end; ++anchor) {
    const VirconIrNode *node = &program->nodes[anchor];
    if (node->frame_reservation)
      local_words = node->frame_local_words;
    if (node->debug_frame != NULL)
      break;
  }
  if (anchor == end || local_words == 0 || !program->nodes[anchor].debug_frame_locals)
    return true;

  size_t candidates[VIRCON_IR_FRAME_SLOT_LIMIT], candidate_count = 0;
  for (size_t i = 0; i < slot_count; ++i)
    if (colors[i] >= 0 && slots[i] < 0 && -(int64_t)slots[i] <= local_words)
      candidates[candidate_count++] = i;
  if (candidate_count == 0)
    return true;

  FrameLivenessSet previous = {0};
  for (size_t i = anchor; i < end; ++i) {
    VirconIrNode *node = &program->nodes[i];
    if (node->kind != VIRCON_IR_NODE_INSTRUCTION)
      continue;
    if (node->opcode == VIRCON_IR_OPCODE_POP && node->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
        node->operands[0].reg == VIRCON_IR_REGISTER_BP)
      return true;
    uint64_t *liveness = i == anchor ? live_outs : live_ins;
    FrameLivenessSet current = {.words = liveness + (i - first) * words};
    VirconIrDebugHome changes[VIRCON_IR_FRAME_SLOT_LIMIT];
    size_t change_count = 0;
    for (size_t c = 0; c < candidate_count; ++c) {
      size_t slot = candidates[c];
      bool live = frame_liveness_contains(current, slot);
      if (previous.words == NULL || live != frame_liveness_contains(previous, slot))
        changes[change_count++] = (VirconIrDebugHome){slots[slot], live ? colors[slot] : VIRCON_IR_DEBUG_UNAVAILABLE};
    }
    previous = current;
    if (change_count == 0)
      continue;
    node->debug_homes = malloc(change_count * sizeof(*node->debug_homes));
    if (node->debug_homes == NULL) {
      /* Keep this frame uncolored if the full timeline cannot be retained.
       * Label records still describe its dedicated loop registers. */
      for (size_t j = anchor; j < i; ++j)
        if (program->nodes[j].kind == VIRCON_IR_NODE_INSTRUCTION) {
          free(program->nodes[j].debug_homes);
          program->nodes[j].debug_homes = NULL;
          program->nodes[j].debug_home_count = 0;
        }
      return false;
    }
    memcpy(node->debug_homes, changes, change_count * sizeof(*changes));
    node->debug_home_count = change_count;
  }
  return true;
}

/* Allocate one native frame. A frame word is a mutable virtual scalar, not an
 * SSA definition: all reaching assignments use the same allocated register.
 * Stack words left uncolored are the spills, retaining their original loads
 * and stores. This needs no edge copies or changes to the calling convention. */
static size_t allocate_scalar_frame(VirconIrProgram *program, const IrCfg *cfg, size_t first, size_t end,
                                    const NativeFrames *frames) {
  size_t rewritten = 0;
  int32_t slots[VIRCON_IR_FRAME_SLOT_LIMIT];
  bool eligible[VIRCON_IR_FRAME_SLOT_LIMIT];
  size_t references[VIRCON_IR_FRAME_SLOT_LIMIT] = {0}, slot_count = 0, count = end - first;
  uint32_t forbidden[VIRCON_IR_FRAME_SLOT_LIMIT] = {0};
  int colors[VIRCON_IR_FRAME_SLOT_LIMIT];
  uint64_t *uses = NULL, *definitions = NULL, *live_ins = NULL, *live_outs = NULL, *interference = NULL;
  uint32_t *reg_uses = NULL, *reg_definitions = NULL, *reg_ins = NULL, *reg_outs = NULL;
  bool *unknown_reads = NULL;
  size_t words;
  for (size_t i = first; i < end; ++i) {
    const VirconIrNode *node = &program->nodes[i];
    for (size_t j = 0; j < node->operand_count; ++j) {
      const VirconIrOperand *operand = &node->operands[j];
      if (node->opcode == VIRCON_IR_OPCODE_MOV && j == 0 && scalar_unknown_memory(operand))
        return 0; /* An unclassified writer can change any virtual frame word. */
      int32_t slot;
      size_t index;
      if (!frame_slot_operand(operand, &slot) || slot >= 0)
        continue;
      if (!find_frame_liveness_slot(slots, slot_count, slot, &index)) {
        if (slot_count == VIRCON_IR_FRAME_SLOT_LIMIT)
          return 0;
        index = slot_count++;
        slots[index] = slot;
        eligible[index] = true;
        colors[index] = -1;
      }
      ++references[index];
      if (node->opcode != VIRCON_IR_OPCODE_MOV || node->operand_count != 2 ||
          (node->operands[1 - j].kind != VIRCON_IR_OPERAND_REGISTER &&
           node->operands[1 - j].kind != VIRCON_IR_OPERAND_IMMEDIATE))
        eligible[index] = false;
    }
  }
  if (slot_count == 0)
    return 0;
  words = (slot_count + 63u) / 64u;
  if (count > (16u * 1024u * 1024u) / sizeof(uint64_t) / words)
    return 0;
  uses = calloc(count * words, sizeof(uint64_t));
  definitions = calloc(count * words, sizeof(uint64_t));
  live_ins = calloc(count * words, sizeof(uint64_t));
  live_outs = calloc(count * words, sizeof(uint64_t));
  interference = calloc(slot_count * words, sizeof(uint64_t));
  reg_uses = calloc(count, sizeof(uint32_t));
  reg_definitions = calloc(count, sizeof(uint32_t));
  reg_ins = calloc(count, sizeof(uint32_t));
  reg_outs = calloc(count, sizeof(uint32_t));
  unknown_reads = calloc(count, sizeof(bool));
  if (uses == NULL || definitions == NULL || live_ins == NULL || live_outs == NULL || interference == NULL ||
      reg_uses == NULL || reg_definitions == NULL || reg_ins == NULL || reg_outs == NULL || unknown_reads == NULL)
    goto done;
  for (size_t i = 0; i < count; ++i) {
    const VirconIrNode *node = &program->nodes[first + i];
    register_use_def_with_callees(program, cfg, frames, node, &reg_uses[i], &reg_definitions[i]);
    for (size_t j = 0; j < node->operand_count; ++j) {
      const VirconIrOperand *operand = &node->operands[j];
      int32_t slot;
      size_t index;
      if (scalar_unknown_memory(operand))
        unknown_reads[i] = true;
      if (frame_slot_operand(operand, &slot) && find_frame_liveness_slot(slots, slot_count, slot, &index)) {
        FrameLivenessSet set = {.words = (node->opcode == VIRCON_IR_OPCODE_MOV && j == 0
            ? definitions : uses) + i * words};
        frame_liveness_set(set, index);
      }
    }
    if (node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_SETS &&
        node->frame_zero_words != 0) {
      for (size_t index = 0; index < slot_count; ++index)
        if (slots[index] < 0 && -(int64_t)slots[index] <= node->frame_zero_words) {
          /* These locals receive their zero through memory, so keep them in
           * memory. Independently defined temporaries can still be colored. */
          eligible[index] = false;
          frame_liveness_set((FrameLivenessSet){.words = definitions + i * words}, index);
        }
    } else if (unknown_reads[i] ||
               (node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_SETS)) {
      for (size_t word = 0; word < words; ++word)
        uses[i * words + word] = UINT64_MAX;
      reg_uses[i] = reg_definitions[i] = ALL_IR_REGISTERS;
    }
  }
  bool changed;
  do {
    changed = false;
    for (size_t cursor = count; cursor != 0; --cursor) {
      size_t i = cursor - 1, global = first + i;
      const VirconIrNode *node = &program->nodes[global];
      bool indirect = node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_JMP &&
                      node->operand_count == 1 && node->operands[0].kind != VIRCON_IR_OPERAND_SYMBOL;
      uint32_t reg_out = indirect ? ALL_IR_REGISTERS : 0;
      for (size_t word = 0; word < words; ++word)
        live_outs[i * words + word] = indirect ? UINT64_MAX : 0;
      for (size_t edge = 0; edge < cfg->successor_counts[global]; ++edge) {
        size_t target = cfg->successors[global][edge];
        if (target < first || target >= end)
          continue; /* Traps and exits cannot return to this frame. */
        target -= first;
        reg_out |= reg_ins[target];
        for (size_t word = 0; word < words; ++word)
          live_outs[i * words + word] |= live_ins[target * words + word];
      }
      uint32_t reg_in = reg_uses[i] | (reg_out & ~reg_definitions[i]);
      changed |= reg_ins[i] != reg_in;
      reg_ins[i] = reg_in;
      reg_outs[i] = reg_out;
      for (size_t word = 0; word < words; ++word) {
        size_t index = i * words + word;
        uint64_t in = uses[index] | (live_outs[index] & ~definitions[index]);
        changed |= live_ins[index] != in;
        live_ins[index] = in;
      }
    }
  } while (changed);
  for (size_t i = 0; i < slot_count; ++i)
    if (frame_liveness_contains((FrameLivenessSet){.words = live_ins}, i))
      eligible[i] = false; /* Incoming/uninitialized storage has no register definition. */
  for (size_t node = 0; node < count; ++node) {
    FrameLivenessSet in = {.words = live_ins + node * words};
    FrameLivenessSet out = {.words = live_outs + node * words};
    FrameLivenessSet definition = {.words = definitions + node * words};
    for (size_t i = 0; i < slot_count; ++i) {
      bool live_in = frame_liveness_contains(in, i), live_out = frame_liveness_contains(out, i);
      bool defined = frame_liveness_contains(definition, i);
      if (live_in)
        forbidden[i] |= reg_ins[node];
      if (live_out)
        forbidden[i] |= reg_outs[node] | reg_definitions[node];
      if (defined)
        forbidden[i] |= reg_outs[node] | reg_definitions[node];
      FrameLivenessSet neighbors = {.words = interference + i * words};
      for (size_t j = 0; j < slot_count; ++j)
        if (i != j && ((live_in && frame_liveness_contains(in, j)) ||
                       ((live_out || defined) && frame_liveness_contains(out, j)))) {
          frame_liveness_set(neighbors, j);
          frame_liveness_set((FrameLivenessSet){.words = interference + j * words}, i);
        }
    }
  }
  /* Greedy coloring favors frequently accessed scalars. Existing machine
   * registers are precolored interference constraints, including the reserved
   * loop registers. Uncolored scalars retain their existing frame spill slots. */
  for (size_t step = 0; step < slot_count; ++step) {
    size_t best = SIZE_MAX;
    for (size_t i = 0; i < slot_count; ++i)
      if (eligible[i] && (best == SIZE_MAX || references[i] > references[best]))
        best = i;
    if (best == SIZE_MAX)
      break;
    eligible[best] = false;
    uint32_t unavailable = forbidden[best];
    for (size_t i = 0; i < slot_count; ++i)
      if (colors[i] >= 0 && frame_liveness_contains(
          (FrameLivenessSet){.words = interference + best * words}, i))
        unavailable |= UINT32_C(1) << colors[i];
    for (int reg = VIRCON_IR_REGISTER_R8; reg >= VIRCON_IR_REGISTER_R0; --reg)
      if ((unavailable & (UINT32_C(1) << reg)) == 0) { colors[best] = reg; break; }
    if (colors[best] < 0)
      for (int reg = VIRCON_IR_REGISTER_R9; reg <= VIRCON_IR_REGISTER_R13; ++reg)
        if ((ALLOCATABLE_REGISTERS & ~unavailable & (UINT32_C(1) << reg)) != 0) {
          colors[best] = reg;
          break;
        }
  }
  if (!record_scalar_debug_homes(program, first, end, slots, colors, slot_count, live_ins, live_outs, words))
    goto done;
  for (size_t i = first; i < end; ++i) {
    VirconIrNode *node = &program->nodes[i];
    for (size_t j = 0; j < node->operand_count; ++j) {
      VirconIrOperand *operand = &node->operands[j];
      int32_t slot;
      size_t index;
      if (frame_slot_operand(operand, &slot) && find_frame_liveness_slot(slots, slot_count, slot, &index) &&
          colors[index] >= 0) {
        memset(operand, 0, sizeof(*operand));
        operand->kind = VIRCON_IR_OPERAND_REGISTER;
        operand->reg = (VirconIrRegister)colors[index];
        ++rewritten;
      }
    }
  }
done:
  free(uses);
  free(definitions);
  free(live_ins);
  free(live_outs);
  free(interference);
  free(reg_uses);
  free(reg_definitions);
  free(reg_ins);
  free(reg_outs);
  free(unknown_reads);
  return rewritten;
}

static bool frame_prologue(const VirconIrNode *node) {
  return node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_PUSH &&
         node->operand_count == 1 && node->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
         node->operands[0].reg == VIRCON_IR_REGISTER_BP;
}

/* Compiler frames share a single RET. Jump tables are emitted after it. */
static size_t frame_end(const VirconIrProgram *program, size_t first) {
  for (size_t i = first + 1; i < program->count; ++i)
    if (program->nodes[i].kind == VIRCON_IR_NODE_INSTRUCTION && program->nodes[i].opcode == VIRCON_IR_OPCODE_RET)
      return i + 1;
  return 0;
}

static size_t allocate_frames(VirconIrProgram *program, const IrCfg *cfg) {
  size_t rewritten = 0;
  for (size_t i = 0; i < program->count; ++i) {
    if (!frame_prologue(&program->nodes[i]))
      continue;
    size_t end = frame_end(program, i);
    if (end == 0)
      break;
    rewritten += allocate_scalar_frame(program, cfg, i, end, NULL);
    i = end - 1;
  }
  return rewritten;
}

/* Summarize the allocated body, including any registers introduced by
 * coloring. Unknown transfers and callees retain the full ABI fallback. */
static void summarize_frame(const VirconIrProgram *program, const IrCfg *cfg, const NativeFrames *frames,
                            NativeFrame *frame) {
  for (size_t i = frame->first; i < frame->end; ++i) {
    const VirconIrNode *node = &program->nodes[i];
    uint32_t use, definition;
    register_use_def_with_callees(program, cfg, frames, node, &use, &definition);
    frame->reads |= use;
    frame->writes |= definition;
    if (node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_JMP &&
        node->operands[0].kind != VIRCON_IR_OPERAND_SYMBOL) {
      frame->reads = frame->writes = ALL_IR_REGISTERS;
      break;
    }
    for (size_t edge = 0; edge < cfg->successor_counts[i]; ++edge) {
      size_t target = cfg->successors[i][edge];
      if (target >= frame->first && target < frame->end)
        continue;
      target = skip_labels(program, target);
      /* Bounds checks commonly jump to the shared, nonreturning HLT. */
      if (target >= program->count || program->nodes[target].kind != VIRCON_IR_NODE_INSTRUCTION ||
          program->nodes[target].opcode != VIRCON_IR_OPCODE_HLT) {
        frame->reads = frame->writes = ALL_IR_REGISTERS;
        frame->summarized = true;
        return;
      }
    }
  }
  frame->summarized = true;
}

static size_t allocate_frames_with_callees(VirconIrProgram *program, const IrCfg *cfg) {
  size_t capacity = 0, rewritten = 0;
  for (size_t i = 0; i < program->count; ++i)
    capacity += frame_prologue(&program->nodes[i]);
  if (capacity == 0)
    return 0;
  NativeFrames frames = {.items = calloc(capacity, sizeof(*frames.items))};
  if (frames.items == NULL)
    return allocate_frames(program, cfg);
  for (size_t i = 0; i < program->count; ++i) {
    if (!frame_prologue(&program->nodes[i]))
      continue;
    size_t end = frame_end(program, i);
    if (end == 0)
      break;
    frames.items[frames.count++] = (NativeFrame){.first = i, .end = end, .next = i};
    i = end - 1;
  }
  /* Process callees before callers without recursing on the host stack.
   * Calls back into a pending frame use the conservative ABI. */
  for (size_t i = 0; i < frames.count; ++i) {
    NativeFrame *frame = &frames.items[i];
    if (frame->started)
      continue;
    frame->started = true;
    while (frame != NULL) {
      if (frame->next < frame->end) {
        NativeFrame *callee = direct_callee_frame(program, cfg, &frames, &program->nodes[frame->next++]);
        if (callee != NULL && !callee->started) {
          callee->parent = frame;
          callee->started = true;
          frame = callee;
        }
        continue;
      }
      rewritten += allocate_scalar_frame(program, cfg, frame->first, frame->end, &frames);
      summarize_frame(program, cfg, &frames, frame);
      frame = frame->parent;
    }
  }
  free(frames.items);
  return rewritten;
}

size_t vircon_ir_allocate_scalars(VirconIrProgram *program, bool analyze_calls) {
  IrCfg cfg;
  if (!build_ir_cfg(program, &cfg))
    return 0;
  size_t rewritten = analyze_calls ? allocate_frames_with_callees(program, &cfg) : allocate_frames(program, &cfg);
  dispose_ir_cfg(&cfg);
  return rewritten;
}

typedef struct RegisterConstants {
  uint32_t values[VIRCON_IR_REGISTER_R14];
  uint32_t known;
  bool reached;
} RegisterConstants;

static bool cfg_constant_operand(const RegisterConstants *state, const VirconIrOperand *operand, uint32_t *value) {
  if (operand->kind == VIRCON_IR_OPERAND_IMMEDIATE) {
    *value = operand->immediate;
    return true;
  }
  if (operand->kind != VIRCON_IR_OPERAND_REGISTER || operand->reg >= VIRCON_IR_REGISTER_R14 ||
      !(state->known & (UINT32_C(1) << operand->reg)))
    return false;
  *value = state->values[operand->reg];
  return true;
}

static RegisterConstants merge_register_constants(const IrCfg *cfg, const RegisterConstants *outputs, size_t index) {
  RegisterConstants merged = {.reached = cfg->roots[index]};
  for (size_t edge = cfg->predecessor_offsets[index]; edge < cfg->predecessor_offsets[index + 1]; ++edge) {
    const RegisterConstants *pred = &outputs[cfg->predecessors[edge]];
    if (!pred->reached)
      continue;
    if (!merged.reached) {
      merged = *pred;
      continue;
    }
    merged.known &= pred->known;
    for (size_t reg = 0; reg < VIRCON_IR_REGISTER_R14; ++reg)
      if ((merged.known & (UINT32_C(1) << reg)) && merged.values[reg] != pred->values[reg])
        merged.known &= ~(UINT32_C(1) << reg);
  }
  return merged;
}

static bool integer_register_result(const VirconIrNode *node, const RegisterConstants *input,
                                    uint32_t *result, bool *comparison) {
  if (node->kind != VIRCON_IR_NODE_INSTRUCTION || node->operand_count != 2 ||
      node->operands[0].kind != VIRCON_IR_OPERAND_REGISTER || node->operands[0].reg >= VIRCON_IR_REGISTER_R14)
    return false;
  uint32_t left, right;
  if (!cfg_constant_operand(input, &node->operands[1], &right))
    return false;
  if (node->opcode == VIRCON_IR_OPCODE_MOV) {
    *result = right;
    *comparison = false;
    return true;
  }
  return cfg_constant_operand(input, &node->operands[0], &left) &&
         fold_integer_operation(node->opcode, left, right, result, comparison);
}

static bool constant_states_equal(const RegisterConstants *a, const RegisterConstants *b) {
  if (a->reached != b->reached || a->known != b->known)
    return false;
  for (size_t reg = 0; reg < VIRCON_IR_REGISTER_R14; ++reg)
    if ((a->known & (UINT32_C(1) << reg)) && a->values[reg] != b->values[reg])
      return false;
  return true;
}

static bool fold_cfg_instruction(VirconIrNode *node, const RegisterConstants *input, bool *remove) {
  uint32_t value;
  bool comparison;
  if (node->kind != VIRCON_IR_NODE_INSTRUCTION || node->operand_count != 2)
    return false;
  if ((node->opcode == VIRCON_IR_OPCODE_JT || node->opcode == VIRCON_IR_OPCODE_JF) &&
      cfg_constant_operand(input, &node->operands[0], &value)) {
    if ((node->opcode == VIRCON_IR_OPCODE_JT) != (value != 0)) {
      *remove = true;
    } else {
      node->opcode = VIRCON_IR_OPCODE_JMP;
      node->operands[0] = node->operands[1];
      node->operands[1] = (VirconIrOperand){0};
      node->operand_count = 1;
    }
    return true;
  }
  /* A register RHS occupies no extra ROM word. Track its value for later
   * users, but only materialize a folded constant when the instruction
   * already pays for an immediate word. */
  if (node->opcode != VIRCON_IR_OPCODE_MOV && node->operands[1].kind == VIRCON_IR_OPERAND_IMMEDIATE &&
      integer_register_result(node, input, &value, &comparison)) {
    rewrite_as_constant_move(node, value, comparison);
    return true;
  }
  return false;
}

/* Only rewrite after convergence, keeping both edges of conditionals in the
 * analysis. An unresolved loop backedge can invalidate a promising fact. */
size_t vircon_ir_propagate_constants(VirconIrProgram *program) {
  IrCfg cfg;
  size_t count = program->count, rewritten = 0;
  if (count > (64u * 1024u * 1024u) / sizeof(RegisterConstants) || !build_ir_cfg(program, &cfg))
    return 0;
  RegisterConstants *outputs = calloc(count, sizeof(*outputs));
  if (outputs == NULL) {
    dispose_ir_cfg(&cfg);
    return 0;
  }

  bool changed;
  do {
    changed = false;
    for (size_t i = 0; i < count; ++i) {
      RegisterConstants result = merge_register_constants(&cfg, outputs, i);
      if (!result.reached)
        continue;
      const VirconIrNode *node = &program->nodes[i];
      uint32_t value, use, definition;
      bool comparison;
      bool known = integer_register_result(node, &result, &value, &comparison);
      register_use_def(node, &use, &definition);
      result.known &= ~definition;
      if (known) {
        VirconIrRegister reg = node->operands[0].reg;
        result.known |= UINT32_C(1) << reg;
        result.values[reg] = value;
      }
      changed |= !constant_states_equal(&outputs[i], &result);
      outputs[i] = result;
    }
  } while (changed);

  size_t write = 0;
  for (size_t i = 0; i < count; ++i) {
    VirconIrNode *node = &program->nodes[i];
    RegisterConstants input = merge_register_constants(&cfg, outputs, i);
    bool remove = false;
    if (input.reached)
      rewritten += fold_cfg_instruction(node, &input, &remove);
    if (remove) {
      dispose_node(node);
      continue;
    }
    if (write != i) {
      program->nodes[write] = *node;
      memset(node, 0, sizeof(*node));
    }
    ++write;
  }
  program->count = write;
  free(outputs);
  dispose_ir_cfg(&cfg);
  return rewritten;
}

static bool removable_register_move(const VirconIrNode *node, uint32_t live_after) {
  return node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_MOV &&
         node->operand_count == 2 && node->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
         node->operands[0].reg < VIRCON_IR_REGISTER_R14 &&
         !(live_after & (UINT32_C(1) << node->operands[0].reg)) &&
         (node->operands[1].kind == VIRCON_IR_OPERAND_REGISTER ||
          node->operands[1].kind == VIRCON_IR_OPERAND_IMMEDIATE);
}

size_t vircon_ir_eliminate_dead_register_writes(VirconIrProgram *program) {
  IrCfg cfg;
  size_t count = program->count, removed = 0;
  if (!build_ir_cfg(program, &cfg))
    return 0;
  uint32_t *live_before = calloc(count, sizeof(*live_before));
  bool *dead = calloc(count, sizeof(*dead));
  if (live_before == NULL || dead == NULL)
    goto done;

  bool changed;
  do {
    changed = false;
    for (size_t cursor = count; cursor != 0; --cursor) {
      size_t i = cursor - 1;
      const VirconIrNode *node = &program->nodes[i];
      uint32_t live = 0;
      /* Keep the native register state available to the debugger at HLT,
       * including the shared trap. An indirect jump may read any register
       * at its destination. */
      if (node->kind == VIRCON_IR_NODE_INSTRUCTION &&
          (node->opcode == VIRCON_IR_OPCODE_HLT ||
           (node->opcode == VIRCON_IR_OPCODE_JMP && node->operands[0].kind != VIRCON_IR_OPERAND_SYMBOL)))
        live = ALL_IR_REGISTERS;
      for (size_t edge = 0; edge < cfg.successor_counts[i]; ++edge)
        live |= live_before[cfg.successors[i][edge]];
      dead[i] = removable_register_move(node, live);
      if (!dead[i]) {
        uint32_t use, definition;
        register_use_def(node, &use, &definition);
        live = use | (live & ~definition);
      }
      changed |= live_before[i] != live;
      live_before[i] = live;
    }
  } while (changed);

  size_t write = 0;
  for (size_t i = 0; i < count; ++i) {
    VirconIrNode *node = &program->nodes[i];
    if (dead[i]) {
      dispose_node(node);
      ++removed;
      continue;
    }
    if (write != i) {
      program->nodes[write] = *node;
      memset(node, 0, sizeof(*node));
    }
    ++write;
  }
  program->count = write;
done:
  free(live_before);
  free(dead);
  dispose_ir_cfg(&cfg);
  return removed;
}

#define SPILL_SLOT_LIMIT 64u

static bool register_move(const VirconIrNode *node, VirconIrRegister dst, VirconIrRegister src) {
  return node->kind == VIRCON_IR_NODE_INSTRUCTION && node->opcode == VIRCON_IR_OPCODE_MOV &&
         node->operand_count == 2 && node->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
         node->operands[0].reg == dst && node->operands[1].kind == VIRCON_IR_OPERAND_REGISTER &&
         node->operands[1].reg == src;
}

/* The compiler can take BP's address to initialize the unshifted local area. */
static bool bulk_local_zeroing(const VirconIrNode *nodes, uint32_t locals) {
  const VirconIrNode *sub = &nodes[1], *sets = &nodes[2];
  return locals != 0 && register_move(&nodes[0], VIRCON_IR_REGISTER_R13, VIRCON_IR_REGISTER_BP) &&
         sub->kind == VIRCON_IR_NODE_INSTRUCTION && sub->opcode == VIRCON_IR_OPCODE_ISUB &&
         sub->operand_count == 2 && sub->operands[0].kind == VIRCON_IR_OPERAND_REGISTER &&
         sub->operands[0].reg == VIRCON_IR_REGISTER_R13 && sub->operands[1].kind == VIRCON_IR_OPERAND_IMMEDIATE &&
         sub->operands[1].immediate == locals && sets->kind == VIRCON_IR_NODE_INSTRUCTION &&
         sets->opcode == VIRCON_IR_OPCODE_SETS && sets->frame_zero_words == locals;
}

static size_t spill_index(const VirconIrOperand *operand, uint32_t locals) {
  int32_t displacement;
  if (!frame_slot_operand(operand, &displacement) || -(int64_t)displacement <= locals)
    return SIZE_MAX;
  return (size_t)(-(int64_t)displacement - locals - 1);
}

static bool collect_spills(const VirconIrNode *nodes, size_t count, uint32_t locals,
                           uint32_t outgoing, size_t capacity, bool *used) {
  for (size_t i = 0; i < count; ++i) {
    const VirconIrNode *node = &nodes[i];
    if (node->kind == VIRCON_IR_NODE_LABEL)
      continue;
    if (node->kind != VIRCON_IR_NODE_INSTRUCTION)
      return false;
    if (count - i >= 3 && bulk_local_zeroing(node, locals)) {
      i += 2;
      continue;
    }
    if (node->opcode == VIRCON_IR_OPCODE_SETS || node->opcode == VIRCON_IR_OPCODE_PUSH ||
        node->opcode == VIRCON_IR_OPCODE_POP ||
        ((node->opcode == VIRCON_IR_OPCODE_CALL || node->opcode == VIRCON_IR_OPCODE_JMP) &&
         node->operands[0].kind != VIRCON_IR_OPERAND_SYMBOL))
      return false;
    for (size_t j = 0; j < node->operand_count; ++j) {
      const VirconIrOperand *operand = &node->operands[j];
      if (scalar_unknown_memory(operand) ||
          (operand->kind == VIRCON_IR_OPERAND_REGISTER && operand->reg >= VIRCON_IR_REGISTER_R14) ||
          (operand->kind == VIRCON_IR_OPERAND_MEMORY_REGISTER &&
           (operand->reg == VIRCON_IR_REGISTER_R14 || operand->reg == VIRCON_IR_REGISTER_R15)))
        return false;
      if (operand->kind == VIRCON_IR_OPERAND_MEMORY_REGISTER && operand->reg == VIRCON_IR_REGISTER_SP) {
        int32_t displacement = operand->has_displacement ? operand->displacement : 0;
        if (displacement < 0 || (uint32_t)displacement >= outgoing)
          return false;
      }
      size_t slot = spill_index(operand, locals);
      if (slot != SIZE_MAX) {
        if (slot >= capacity)
          return false;
        used[slot] = true;
      }
    }
  }
  return true;
}

/* Retain local offsets and keep outgoing arguments relative to the resized
 * SP. Only temporary words that still have native frame accesses are packed. */
static size_t compact_frame_spills(VirconIrProgram *program, size_t reservation, size_t end) {
  VirconIrNode *frame = &program->nodes[reservation];
  uint32_t locals = frame->frame_local_words, outgoing = frame->frame_outgoing_words;
  uint32_t old_words = frame->operands[1].immediate;
  if ((uint64_t)locals + outgoing >= old_words || reservation < 2 || end - reservation < 4 ||
      !frame_prologue(&program->nodes[reservation - 2]) ||
      !register_move(&program->nodes[reservation - 1], VIRCON_IR_REGISTER_BP, VIRCON_IR_REGISTER_SP) ||
      !register_move(&program->nodes[end - 3], VIRCON_IR_REGISTER_SP, VIRCON_IR_REGISTER_BP) ||
      program->nodes[end - 2].kind != VIRCON_IR_NODE_INSTRUCTION ||
      program->nodes[end - 2].opcode != VIRCON_IR_OPCODE_POP ||
      program->nodes[end - 2].operands[0].kind != VIRCON_IR_OPERAND_REGISTER ||
      program->nodes[end - 2].operands[0].reg != VIRCON_IR_REGISTER_BP)
    return 0;
  size_t capacity = old_words - locals - outgoing;
  size_t first = reservation + 1, body_end = end - 3;
  bool used[SPILL_SLOT_LIMIT] = {0};
  if (capacity > SPILL_SLOT_LIMIT ||
      !collect_spills(program->nodes + first, body_end - first, locals, outgoing, capacity, used))
    return 0;
  size_t mapping[SPILL_SLOT_LIMIT], kept = 0;
  for (size_t i = 0; i < capacity; ++i)
    if (used[i])
      mapping[i] = kept++;
  if (kept == capacity)
    return 0;
  for (size_t i = first; i < body_end; ++i) {
    VirconIrNode *node = &program->nodes[i];
    for (size_t j = 0; j < node->operand_count; ++j) {
      VirconIrOperand *operand = &node->operands[j];
      size_t slot = spill_index(operand, locals);
      if (slot != SIZE_MAX)
        operand->displacement += (int32_t)(slot - mapping[slot]);
    }
  }
  frame->operands[1].immediate = locals + outgoing + (uint32_t)kept;
  return capacity - kept;
}

size_t vircon_ir_compact_spills(VirconIrProgram *program) {
  if (program->native_stack_observable)
    return 0;
  size_t reclaimed = 0;
  for (size_t i = 0; i < program->count; ++i) {
    if (!program->nodes[i].frame_reservation)
      continue;
    size_t end = frame_end(program, i);
    if (end == 0)
      break;
    reclaimed += compact_frame_spills(program, i, end);
    i = end - 1;
  }
  if (reclaimed == 0)
    return 0;
  size_t write = 0;
  for (size_t i = 0; i < program->count; ++i) {
    VirconIrNode *node = &program->nodes[i];
    if (node->frame_reservation && node->operands[1].immediate == 0) {
      dispose_node(node);
      continue;
    }
    if (write != i) {
      program->nodes[write] = *node;
      memset(node, 0, sizeof(*node));
    }
    ++write;
  }
  program->count = write;
  return reclaimed;
}
