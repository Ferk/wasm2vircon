/* Compiler-owned decoded Wasm model, isolated from Binaryen's C API. */

#ifndef WASM2VIRCON_WASM_MODULE_H
#define WASM2VIRCON_WASM_MODULE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "diagnostics.h"
#include "wasm_offsets.h"

/* Value types retained by the restricted Wasm frontend. */
typedef enum WasmValueType {
  WASM_VALUE_NONE,
  WASM_VALUE_I32,
  WASM_VALUE_F32,
  WASM_VALUE_I64,
  WASM_VALUE_OTHER
} WasmValueType;
/* Expression forms that can cross from Binaryen into compiler-owned code. */
typedef enum WasmExprKind {
  WASM_EXPR_NOP,
  WASM_EXPR_BLOCK,
  WASM_EXPR_LOOP,
  WASM_EXPR_BR,
  WASM_EXPR_BR_IF,
  WASM_EXPR_BR_TABLE,
  WASM_EXPR_CALL,
  WASM_EXPR_CALL_INDIRECT,
  WASM_EXPR_I32_CONST,
  WASM_EXPR_I64_CONST,
  WASM_EXPR_F32_CONST,
  WASM_EXPR_UNREACHABLE,
  WASM_EXPR_IF,
  WASM_EXPR_LOCAL_GET,
  WASM_EXPR_LOCAL_SET,
  WASM_EXPR_LOAD,
  WASM_EXPR_STORE,
  WASM_EXPR_I64_CONST_STORE,
  WASM_EXPR_I64_LOAD_STORE,
  WASM_EXPR_I64_WORD_EXTRACT,
  WASM_EXPR_I64_LOAD_STORE_LOCAL_TEE,
  WASM_EXPR_I64_LOCAL_WORD_EXTRACT,
  WASM_EXPR_I64_LOCAL_TEE_WORD_EXTRACT,
  WASM_EXPR_I64_PACKED_I32_STORE,
  WASM_EXPR_UNARY,
  WASM_EXPR_BINARY,
  WASM_EXPR_SELECT,
  WASM_EXPR_RETURN,
  WASM_EXPR_DROP,
  WASM_EXPR_STACK_POINTER_GET,
  WASM_EXPR_STACK_POINTER_SET,
  WASM_EXPR_GLOBAL_GET,
  WASM_EXPR_GLOBAL_SET,
  WASM_EXPR_MEMORY_COPY,
  WASM_EXPR_MEMORY_FILL,
  WASM_EXPR_MEMORY_SIZE,
  WASM_EXPR_MEMORY_GROW
} WasmExprKind;
/* Supported unary operations; OTHER preserves a useful rejection diagnostic. */
typedef enum WasmUnaryOp {
  WASM_UNARY_EQZ,
  WASM_UNARY_I64_EQZ,
  WASM_UNARY_I32_POPCNT,
  WASM_UNARY_I32_CLZ,
  WASM_UNARY_I32_CTZ,
  WASM_UNARY_I64_POPCNT,
  WASM_UNARY_I64_CLZ,
  WASM_UNARY_I64_CTZ,
  WASM_UNARY_I32_WRAP_I64,
  WASM_UNARY_I64_EXTEND_I32_S,
  WASM_UNARY_I64_EXTEND_I32_U,
  WASM_UNARY_EXTEND8_S,
  WASM_UNARY_EXTEND16_S,
  WASM_UNARY_CONVERT_I32_S_TO_F32,
  WASM_UNARY_CONVERT_I32_U_TO_F32,
  WASM_UNARY_TRUNC_F32_TO_I32,
  WASM_UNARY_TRUNC_SAT_F32_TO_I32,
  WASM_UNARY_REINTERPRET_F32_TO_I32,
  WASM_UNARY_REINTERPRET_I32_TO_F32,
  WASM_UNARY_F32_NEG,
  WASM_UNARY_F32_ABS,
  WASM_UNARY_F32_FLOOR,
  WASM_UNARY_F32_CEIL,
  WASM_UNARY_F32_TRUNC,
  WASM_UNARY_F32_NEAREST,
  WASM_UNARY_OTHER
} WasmUnaryOp;
/* Supported binary operations; OTHER preserves a useful rejection diagnostic.
 */
typedef enum WasmBinaryOp {
  WASM_BINARY_ADD,
  WASM_BINARY_SUB,
  WASM_BINARY_MUL,
  WASM_BINARY_DIV_S,
  WASM_BINARY_DIV_U,
  WASM_BINARY_REM_S,
  WASM_BINARY_SHL,
  WASM_BINARY_SHR_S,
  WASM_BINARY_AND,
  WASM_BINARY_XOR,
  WASM_BINARY_EQ,
  WASM_BINARY_NE,
  WASM_BINARY_LT_S,
  WASM_BINARY_LT_U,
  WASM_BINARY_GT_S,
  WASM_BINARY_GT_U,
  WASM_BINARY_GE_S,
  WASM_BINARY_GE_U,
  WASM_BINARY_LE_S,
  WASM_BINARY_LE_U,
  WASM_BINARY_OR,
  WASM_BINARY_REM_U,
  WASM_BINARY_SHR_U,
  WASM_BINARY_ROTL,
  WASM_BINARY_ROTR,
  WASM_BINARY_I64_ADD,
  WASM_BINARY_I64_SUB,
  WASM_BINARY_I64_MUL,
  WASM_BINARY_I64_AND,
  WASM_BINARY_I64_OR,
  WASM_BINARY_I64_XOR,
  WASM_BINARY_I64_SHL,
  WASM_BINARY_I64_SHR_U,
  WASM_BINARY_I64_SHR_S,
  WASM_BINARY_I64_ROTL,
  WASM_BINARY_I64_ROTR,
  WASM_BINARY_I64_EQ,
  WASM_BINARY_I64_NE,
  WASM_BINARY_I64_LT_S,
  WASM_BINARY_I64_LT_U,
  WASM_BINARY_I64_LE_S,
  WASM_BINARY_I64_LE_U,
  WASM_BINARY_I64_GT_S,
  WASM_BINARY_I64_GT_U,
  WASM_BINARY_I64_GE_S,
  WASM_BINARY_I64_GE_U,
  WASM_BINARY_F32_ADD,
  WASM_BINARY_F32_SUB,
  WASM_BINARY_F32_MUL,
  WASM_BINARY_F32_DIV,
  WASM_BINARY_F32_EQ,
  WASM_BINARY_F32_NE,
  WASM_BINARY_F32_LE,
  WASM_BINARY_F32_LT,
  WASM_BINARY_F32_GT,
  WASM_BINARY_F32_GE,
  WASM_BINARY_F32_MIN,
  WASM_BINARY_F32_MAX,
  WASM_BINARY_F32_COPYSIGN,
  WASM_BINARY_OTHER
} WasmBinaryOp;

/* One decoded expression with frontend-only diagnostics and child ownership. */
typedef struct WasmExpr {
  WasmExprKind kind;
  /* Frontend-only expression identity for diagnostics. */
  const char *opcode;
  char *path;
  /* Verified DWARF statement, if this expression starts one. */
  char *debug_file;
  uint32_t debug_line, debug_column;
  uint32_t debug_wasm_address; /* Verified offset in the Wasm code section, or zero. */
  char *name;
  /* Case target labels for br_table; name stores its required default label. */
  char **branch_targets;
  size_t branch_target_count;
  /* Declared call_indirect signature. Its final child is the table index;
   * preceding children are arguments in source evaluation order. */
  WasmValueType *signature_params;
  size_t signature_param_count;
  WasmValueType signature_result;
  int32_t i32_value;
  uint64_t i64_value;
  float f32_value;
  WasmValueType value_type;
  uint32_t index, offset, bytes, align, source_offset;
  /* Frontend analysis fact: guaranteed byte alignment, capped at four. */
  uint8_t guaranteed_alignment;
  bool is_signed, is_tee;
  WasmUnaryOp unary_op;
  WasmBinaryOp binary_op;
  struct WasmExpr **children;
  size_t child_count;
} WasmExpr;

typedef struct WasmDebugRange {
  uint32_t start, end;
  uint32_t location; /* Wasm local index, or a RAM word address for linear memory. */
} WasmDebugRange;

typedef struct WasmDebugLocal {
  char *name;
  bool is_unsigned;
} WasmDebugLocal;

/* Lexical scope IDs are one-based. Zero is the function scope. */
typedef struct WasmDebugScope {
  size_t die_offset, parent, depth;
  WasmCodeSpan *ranges;
  size_t range_count;
} WasmDebugScope;

/* Ranges belong to a source variable, which may occupy several Wasm slots. */
typedef struct WasmDebugVariable {
  size_t die_offset, scope;
  uint32_t visible_from;
  char *name;
  WasmValueType type;
  bool is_unsigned, linear_memory;
  WasmDebugRange *ranges;
  size_t range_count;
} WasmDebugVariable;

/* One Wasm function, including imports and its compiler-owned body tree. */
typedef struct WasmFunction {
  /* Stable Wasm function index, including imports. */
  size_t index;
  char *name;
  char *diagnostic_name;
  const char *debug_name; /* Borrows an export or internal name. */
  /* Best function-level source location recovered from input DWARF. */
  char *source_file;
  uint32_t source_line, source_column;
  bool is_import;
  char *import_module, *import_name;
  /* Owned parameter types. Functions may use any practical arity. */
  WasmValueType *params;
  size_t param_count;
  WasmValueType result;
  WasmValueType *locals;
  /* Optional debugger identifiers and types, indexed like local.get. */
  WasmDebugLocal *debug_locals;
  WasmDebugVariable *debug_variables;
  size_t debug_variable_count;
  WasmDebugScope *debug_scopes;
  size_t debug_scope_count;
  size_t local_count;
  WasmExpr *body;
} WasmFunction;

/* An exported internal Wasm function name. */
typedef struct WasmExport {
  char *name, *value;
  bool is_function, is_global, is_table;
} WasmExport;
/* A decoded Wasm global. Defined scalar values are separate from linear memory. */
typedef struct WasmGlobal {
  char *name, *import_module;
  WasmValueType type;
  bool is_mutable, initializer_is_const, is_stack_pointer;
  uint32_t initializer_bits;
} WasmGlobal;
/* An active or passive Wasm data segment in byte-addressed source memory. */
typedef struct WasmDataSegment {
  uint32_t offset;
  unsigned char *bytes;
  size_t size;
  bool is_passive, offset_is_i32_const;
} WasmDataSegment;

/* One statically initialized funcref table. Null entries have NULL slots. */
typedef struct WasmTable {
  char *name;
  uint32_t initial, maximum;
  bool has_max, is_imported, is_funcref;
  char **slots;
} WasmTable;

/* Decoded module state required by validation and lowering. */
typedef struct WasmModule {
  WasmFunction *functions;
  size_t function_count;
  WasmExport *exports;
  size_t export_count;
  bool has_memory, has_imported_memory, memory_is_shared, memory_is_64, memory_has_max;
  uint32_t memory_initial_pages, memory_max_pages;
  size_t memory_count, table_count, global_count, element_segment_count;
  WasmTable *tables;
  WasmGlobal *globals;
  bool table_initialization_supported;
  char *table_initialization_error;
  /* The canonical linker stack-pointer global keeps dedicated ABI handling. */
  bool has_stack_pointer_global, stack_pointer_global_is_valid;
  uint32_t stack_pointer_initial;
  char *stack_pointer_name;
  WasmDataSegment *data_segments;
  size_t data_segment_count;
} WasmModule;

/* Explicit pass allowlist. Additional profiles are opt-in experiments; cleanup
 * remains the compatibility default. NONE is --skip-input-optimization. */
typedef enum WasmInputOptimization {
  WASM_INPUT_NONE,
  WASM_INPUT_CLEANUP,
  WASM_INPUT_LOCALS,
  WASM_INPUT_LOOPS,
  WASM_INPUT_CSE
} WasmInputOptimization;
/* Decodes a Wasm file after the selected in-process normalization profile. */
bool wasm_module_load(const char *path, const char *entry_name, WasmInputOptimization optimization, bool emit_debug,
                      bool ranged_debug, WasmModule *module, Diagnostics *diagnostics);
/* Resolves a decoded global by its module-internal name. */
const WasmGlobal *wasm_module_find_global(const WasmModule *module, const char *name);
/* Writes a Binaryen-decoded module inventory and complete printed Wasm text. */
bool wasm_module_report_profile(const char *path, FILE *stream, Diagnostics *diagnostics);
/* Releases every allocation owned by a decoded module. */
void wasm_module_dispose(WasmModule *module);
/* Finds a function by its internal Wasm name. */
const WasmFunction *wasm_module_find_function(const WasmModule *module, const char *name);
/* Finds one statically decoded table by its internal Wasm name. */
const WasmTable *wasm_module_find_table(const WasmModule *module, const char *name);

#endif
