/* Compiler-owned structured V32 IR between frontend lowering and assembly emission. */

#ifndef WASM2VIRCON_VIRCON_IR_H
#define WASM2VIRCON_VIRCON_IR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "diagnostics.h"

struct WasmFunction;

/* Node categories retained independently from their eventual assembly syntax. */
typedef enum VirconIrNodeKind {
  VIRCON_IR_NODE_INSTRUCTION,
  VIRCON_IR_NODE_LABEL,
  VIRCON_IR_NODE_POINTER
} VirconIrNodeKind;

/* Vircon32 operations currently selectable by the backend. */
typedef enum VirconIrOpcode {
  VIRCON_IR_OPCODE_MOV,
  VIRCON_IR_OPCODE_PUSH,
  VIRCON_IR_OPCODE_POP,
  VIRCON_IR_OPCODE_CALL,
  VIRCON_IR_OPCODE_RET,
  VIRCON_IR_OPCODE_HLT,
  VIRCON_IR_OPCODE_JMP,
  VIRCON_IR_OPCODE_JT,
  VIRCON_IR_OPCODE_JF,
  VIRCON_IR_OPCODE_WAIT,
  VIRCON_IR_OPCODE_IADD,
  VIRCON_IR_OPCODE_ISUB,
  VIRCON_IR_OPCODE_IMUL,
  VIRCON_IR_OPCODE_IDIV,
  VIRCON_IR_OPCODE_IMOD,
  VIRCON_IR_OPCODE_AND,
  VIRCON_IR_OPCODE_OR,
  VIRCON_IR_OPCODE_XOR,
  VIRCON_IR_OPCODE_SHL,
  VIRCON_IR_OPCODE_IEQ,
  VIRCON_IR_OPCODE_INE,
  VIRCON_IR_OPCODE_ILT,
  VIRCON_IR_OPCODE_ILE,
  VIRCON_IR_OPCODE_IGT,
  VIRCON_IR_OPCODE_IGE,
  VIRCON_IR_OPCODE_FADD,
  VIRCON_IR_OPCODE_FSUB,
  VIRCON_IR_OPCODE_FMUL,
  VIRCON_IR_OPCODE_FDIV,
  VIRCON_IR_OPCODE_FMOD,
  VIRCON_IR_OPCODE_FEQ,
  VIRCON_IR_OPCODE_FNE,
  VIRCON_IR_OPCODE_FLT,
  VIRCON_IR_OPCODE_FLE,
  VIRCON_IR_OPCODE_FGT,
  VIRCON_IR_OPCODE_FGE,
  VIRCON_IR_OPCODE_CIF,
  VIRCON_IR_OPCODE_CFI,
  VIRCON_IR_OPCODE_FSGN,
  VIRCON_IR_OPCODE_FABS,
  VIRCON_IR_OPCODE_FLR,
  VIRCON_IR_OPCODE_CEIL,
  VIRCON_IR_OPCODE_ROUND,
  VIRCON_IR_OPCODE_SIN,
  VIRCON_IR_OPCODE_ACOS,
  VIRCON_IR_OPCODE_LOG,
  VIRCON_IR_OPCODE_POW,
  VIRCON_IR_OPCODE_ATAN2,
  VIRCON_IR_OPCODE_IMIN,
  VIRCON_IR_OPCODE_IMAX,
  VIRCON_IR_OPCODE_IABS,
  VIRCON_IR_OPCODE_FMIN,
  VIRCON_IR_OPCODE_FMAX,
  VIRCON_IR_OPCODE_IN,
  VIRCON_IR_OPCODE_OUT,
  VIRCON_IR_OPCODE_SETS,
  VIRCON_IR_OPCODE_COUNT
} VirconIrOpcode;

/* Target registers are values rather than textual assembler names. */
typedef enum VirconIrRegister {
  VIRCON_IR_REGISTER_R0,
  VIRCON_IR_REGISTER_R1,
  VIRCON_IR_REGISTER_R2,
  VIRCON_IR_REGISTER_R3,
  VIRCON_IR_REGISTER_R4,
  VIRCON_IR_REGISTER_R5,
  VIRCON_IR_REGISTER_R6,
  VIRCON_IR_REGISTER_R7,
  VIRCON_IR_REGISTER_R8,
  VIRCON_IR_REGISTER_R9,
  VIRCON_IR_REGISTER_R10,
  VIRCON_IR_REGISTER_R11,
  VIRCON_IR_REGISTER_R12,
  VIRCON_IR_REGISTER_R13,
  VIRCON_IR_REGISTER_R14,
  VIRCON_IR_REGISTER_R15,
  VIRCON_IR_REGISTER_SP,
  VIRCON_IR_REGISTER_BP
} VirconIrRegister;

/* Typed operand forms needed for analysis and target-specific optimization. */
typedef enum VirconIrOperandKind {
  VIRCON_IR_OPERAND_REGISTER,
  VIRCON_IR_OPERAND_IMMEDIATE,
  VIRCON_IR_OPERAND_SYMBOL,
  VIRCON_IR_OPERAND_MEMORY_REGISTER,
  VIRCON_IR_OPERAND_MEMORY_ABSOLUTE
} VirconIrOperandKind;

/* Retains numeric meaning while allowing the emitter to preserve readable notation. */
typedef enum VirconIrIntegerFormat {
  VIRCON_IR_INTEGER_SIGNED_DECIMAL,
  VIRCON_IR_INTEGER_UNSIGNED_DECIMAL,
  VIRCON_IR_INTEGER_HEXADECIMAL
} VirconIrIntegerFormat;

/* One instruction operand; symbol is owned only for VIRCON_IR_OPERAND_SYMBOL.
 * Immediate words on floating opcodes contain f32 bits, not numeric integers. */
typedef struct VirconIrOperand {
  VirconIrOperandKind kind;
  VirconIrRegister reg;
  uint32_t immediate;
  VirconIrIntegerFormat integer_format;
  unsigned hexadecimal_digits;
  int32_t displacement;
  bool has_displacement;
  /* Lowering proved this operand addresses Wasm linear RAM, disjoint from
   * compiler stack/frame storage. Never inferred from a register name. */
  bool is_linear_memory;
  char *symbol;
} VirconIrOperand;

enum { VIRCON_IR_DEBUG_FRAME_SLOT = -2, VIRCON_IR_DEBUG_UNAVAILABLE = -1 };

typedef struct VirconIrDebugHome {
  int32_t slot;
  int reg; /* A register, VIRCON_IR_DEBUG_FRAME_SLOT, or VIRCON_IR_DEBUG_UNAVAILABLE. */
} VirconIrDebugHome;

#define VIRCON_IR_FRAME_SLOT_LIMIT 512u
#define VIRCON_IR_LOOP_HOME_LIMIT 2u

/* One structured instruction, label, or immutable pointer-data entry. */
typedef struct VirconIrNode {
  VirconIrNodeKind kind;
  VirconIrOpcode opcode;
  VirconIrOperand operands[2];
  size_t operand_count;
  char *name;
  char *comment;
  /* Source paths are borrowed from the Wasm module and its expressions. */
  const char *debug_file;
  uint32_t debug_line, debug_column;
  uint32_t debug_wasm_address;
  bool debug_function_entry, debug_function_end;
  /* Borrowed metadata on the last prologue instruction. */
  const struct WasmFunction *debug_frame;
  bool debug_frame_locals;
  /* Changes at this node, or after it when it opens debug_frame. */
  VirconIrDebugHome *debug_homes;
  size_t debug_home_count;
  /* Nonzero only for the compiler prologue SETS that zeros BP-relative locals. */
  uint32_t frame_zero_words;
  /* Emitted on a Wasm function's stack reservation. */
  bool frame_reservation;
  uint32_t frame_local_words, frame_outgoing_words;
} VirconIrNode;

/* Growable sequence of structured V32 IR nodes. */
typedef struct VirconIrProgram {
  VirconIrNode *nodes;
  size_t count, capacity;
  bool native_stack_observable;
} VirconIrProgram;

/* Initializes an empty program. */
void vircon_ir_init(VirconIrProgram *program);
/* Releases all node, operand, and comment storage owned by a program. */
void vircon_ir_dispose(VirconIrProgram *program);
/* Copies and appends one structured target instruction. */
bool vircon_ir_append_instruction(VirconIrProgram *program, VirconIrOpcode opcode, const VirconIrOperand *operands,
                                  size_t operand_count, const char *comment, Diagnostics *diagnostics);
/* Appends a named assembly target without exposing label punctuation to lowering. */
bool vircon_ir_append_label(VirconIrProgram *program, const char *name, Diagnostics *diagnostics);
/* Appends one immutable ROM pointer entry used by generated jump tables. */
bool vircon_ir_append_pointer(VirconIrProgram *program, const char *target, Diagnostics *diagnostics);
/* Strictly decodes one compiler-generated instruction line into structured V32 IR and frees text. */
bool vircon_ir_append_generated_instruction(VirconIrProgram *program, char *text, Diagnostics *diagnostics);
/* Simplifies constants and redundant copies within straight-line regions. */
void vircon_ir_optimize_local(VirconIrProgram *program);
/* Forwards proven linear-memory values and returns the number of loads rewritten. */
size_t vircon_ir_forward_memory(VirconIrProgram *program);
/* Colors scalar frame slots and returns the number of operands rewritten. */
size_t vircon_ir_allocate_scalars(VirconIrProgram *program, bool analyze_calls);
/* Removes frame stores proven dead by compiler-owned control-flow liveness. */
void vircon_ir_eliminate_dead_frame_stores(VirconIrProgram *program);
/* Folds proven integer constants across control-flow joins. */
size_t vircon_ir_propagate_constants(VirconIrProgram *program);
/* Removes dead moves into general registers after allocation. */
size_t vircon_ir_eliminate_dead_register_writes(VirconIrProgram *program);
/* Packs live spill slots and returns the total reservation words reclaimed. */
size_t vircon_ir_compact_spills(VirconIrProgram *program);
/* Checks instruction shape and references in the generated IR. */
bool vircon_ir_check(const VirconIrProgram *program, const char *stage, Diagnostics *diagnostics);

#endif
