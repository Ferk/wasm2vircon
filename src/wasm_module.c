/* Binaryen adapter: decodes Wasm into the compiler-owned frontend model. */

#include "wasm_module.h"

#include <binaryen-c.h>

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wasm_dwarf.h"
#include "wasm_offsets.h"
#include "target_layout.h"

/* Enables every Binaryen proposal while decoding so unsupported constructs can
 * reach the compiler-owned validator. Bulk memory is named explicitly because
 * memory.copy and memory.fill are supported VirconWasm instructions, not
 * optional Binaryen cleanup artifacts. */
static BinaryenFeatures binaryen_decode_features(void) {
  return BinaryenFeatureAll() | BinaryenFeatureBulkMemory() | BinaryenFeatureBulkMemoryOpt();
}

/* Reads one bounded unsigned LEB32 field for the narrow section-metadata scan
 * below. Binaryen remains responsible for all Wasm instruction decoding. */
static bool read_uleb32(const unsigned char *bytes, size_t size, size_t *offset, uint32_t *value) {
  uint32_t result = 0;
  unsigned shift = 0;
  while (*offset < size && shift < 35) {
    unsigned char byte = bytes[(*offset)++];
    result |= (uint32_t)(byte & 0x7Fu) << shift;
    if ((byte & 0x80u) == 0) {
      *value = result;
      return true;
    }
    shift += 7;
  }
  return false;
}

/* Binary metadata which Binaryen's current C API does not expose directly.
 * This is deliberately not a second expression decoder: it only preserves the
 * one-memory and constant-active-data policy while Binaryen decodes all Wasm
 * instructions and expressions. */
typedef struct WasmBinaryMetadata {
  uint32_t memory_count;
  bool active_data_offsets_are_i32_const;
} WasmBinaryMetadata;

/* Reads the small amount of binary module metadata needed before the
 * compiler-owned validator runs. Binaryen 130 exposes memory properties by
 * name but has no memory enumerator. Avoiding its text writer matters here:
 * custom name-section bytes need not be valid UTF-8. */
static bool read_binary_module_metadata(const char *contents, size_t size, WasmBinaryMetadata *metadata,
                                        Diagnostics *diagnostics) {
  const unsigned char *bytes = (const unsigned char *)contents;
  size_t offset = 8;

  metadata->memory_count = 0;
  metadata->active_data_offsets_are_i32_const = true;
  if (size < 8 || memcmp(bytes, "\0asm\1\0\0\0", 8) != 0) {
    diagnostics_error(diagnostics, "input has no valid Wasm header while reading memory metadata");
    return false;
  }
  while (offset < size) {
    unsigned char section_id = bytes[offset++];
    uint32_t section_size;
    size_t section_end;
    if (!read_uleb32(bytes, size, &offset, &section_size) || section_size > size - offset) {
      diagnostics_error(diagnostics, "malformed Wasm section while reading memory metadata");
      return false;
    }
    section_end = offset + section_size;
    if (section_id == 5) {
      if (!read_uleb32(bytes, section_end, &offset, &metadata->memory_count) || offset > section_end) {
        diagnostics_error(diagnostics, "malformed Wasm memory section");
        return false;
      }
    }
    if (section_id == 11) {
      uint32_t count;
      uint32_t index;
      if (!read_uleb32(bytes, section_end, &offset, &count)) {
        diagnostics_error(diagnostics, "malformed Wasm data section");
        return false;
      }
      for (index = 0; index < count; ++index) {
        uint32_t flags;
        uint32_t byte_count;
        if (!read_uleb32(bytes, section_end, &offset, &flags)) {
          diagnostics_error(diagnostics, "malformed Wasm data segment");
          return false;
        }
        /* Passive data and extended active-data forms are rejected later by
         * the normal validator. Stop here: their binary layout is irrelevant
         * once this profile property is known to be false. */
        if (flags == 1 || (flags != 0 && flags != 2)) {
          metadata->active_data_offsets_are_i32_const = false;
          return true;
        }
        if (flags == 2 && !read_uleb32(bytes, section_end, &offset, &byte_count)) {
          diagnostics_error(diagnostics, "malformed Wasm data memory index");
          return false;
        }
        /* MVP active segment offsets must be exactly `i32.const <s32>; end`.
         * A non-constant opcode is a policy failure, not a binary-parser
         * failure, so later validation produces the usual VirconWasm error. */
        if (offset >= section_end || bytes[offset++] != 0x41 ||
            !read_uleb32(bytes, section_end, &offset, &byte_count) || offset >= section_end ||
            bytes[offset++] != 0x0b) {
          metadata->active_data_offsets_are_i32_const = false;
          return true;
        }
        if (!read_uleb32(bytes, section_end, &offset, &byte_count) || byte_count > section_end - offset) {
          diagnostics_error(diagnostics, "malformed Wasm data bytes");
          return false;
        }
        offset += byte_count;
      }
    }
    offset = section_end;
  }
  return true;
}

/* Duplicates a nullable C string for module-owned storage. */
static char *copy_string(const char *source) {
  size_t length;
  char *copy;
  if (source == NULL)
    return NULL;
  length = strlen(source) + 1;
  copy = malloc(length);
  if (copy != NULL)
    memcpy(copy, source, length);
  return copy;
}

typedef struct ExpressionTag {
  WasmExpr *expression;
  WasmCodeSpan original_body;
} ExpressionTag;

typedef struct ExpressionTags {
  ExpressionTag *items;
  size_t count, capacity;
  BinaryenIndex file;
} ExpressionTags;

/* Identifies a function while Binaryen expressions are converted. */
typedef struct DecodeContext {
  size_t function_index;
  const char *function_name;
  const char *source_file;
  uint32_t source_line, source_column;
  const WasmModule *module;
  ExpressionTags *tags;
  BinaryenFunctionRef binaryen_function;
  const WasmDwarfFunctionLocation *dwarf_function;
} DecodeContext;

/* Returns whether a Binaryen function name is useful beyond its numeric index.
 */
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

/* Reports a module-conversion failure with a stable Wasm function identity. */
static void function_error(Diagnostics *diagnostics, const DecodeContext *context, const char *format, ...) {
  char reason[512];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(reason, sizeof(reason), format, arguments);
  va_end(arguments);
  if (has_descriptive_function_name(context->function_name)) {
    if (context->source_file != NULL)
      diagnostics_error(diagnostics, "function %zu '%s' at %s:%u:%u: %s", context->function_index,
                        context->function_name, context->source_file, context->source_line, context->source_column,
                        reason);
    else
      diagnostics_error(diagnostics, "function %zu '%s': %s", context->function_index, context->function_name,
                        reason);
  } else if (context->source_file != NULL)
    diagnostics_error(diagnostics, "function %zu at %s:%u:%u: %s", context->function_index, context->source_file,
                      context->source_line, context->source_column, reason);
  else
    diagnostics_error(diagnostics, "function %zu: %s", context->function_index, reason);
}

/* Reports an expression-conversion failure with opcode and structural path. */
static void expression_error(Diagnostics *diagnostics, const DecodeContext *context, const char *opcode,
                             const char *path, const char *format, ...) {
  char reason[512];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(reason, sizeof(reason), format, arguments);
  va_end(arguments);
  if (has_descriptive_function_name(context->function_name)) {
    if (context->source_file != NULL)
      diagnostics_error(diagnostics,
                        "Wasm %s in function %zu '%s' at %s:%u:%u, expression path %s: %s", opcode,
                        context->function_index, context->function_name, context->source_file, context->source_line,
                        context->source_column, path, reason);
    else
      diagnostics_error(diagnostics, "Wasm %s in function %zu '%s' at expression path %s: %s", opcode,
                        context->function_index, context->function_name, path, reason);
  } else if (context->source_file != NULL)
    diagnostics_error(diagnostics, "Wasm %s in function %zu at %s:%u:%u, expression path %s: %s", opcode,
                      context->function_index, context->source_file, context->source_line, context->source_column, path,
                      reason);
  else
    diagnostics_error(diagnostics, "Wasm %s in function %zu at expression path %s: %s", opcode,
                      context->function_index, path, reason);
}

/* Recursively releases one compiler-owned expression tree. */
static void free_expression(WasmExpr *expression) {
  size_t index;
  if (expression == NULL)
    return;
  for (index = 0; index < expression->child_count; ++index)
    free_expression(expression->children[index]);
  free(expression->children);
  for (index = 0; index < expression->branch_target_count; ++index)
    free(expression->branch_targets[index]);
  free(expression->branch_targets);
  free(expression->signature_params);
  free(expression->debug_file);
  free(expression->path);
  free(expression->name);
  free(expression);
}

/* Maps one Binaryen value type into the restricted frontend type enum. */
static WasmValueType convert_type(BinaryenType type) {
  if (type == BinaryenTypeNone())
    return WASM_VALUE_NONE;
  if (type == BinaryenTypeInt32())
    return WASM_VALUE_I32;
  if (type == BinaryenTypeFloat32())
    return WASM_VALUE_F32;
  if (type == BinaryenTypeInt64())
    return WASM_VALUE_I64;
  return WASM_VALUE_OTHER;
}

/* Defined beside the profile-report formatting helpers below. */
static const char *binaryen_type_name(BinaryenType type);

/* Expands a Binaryen parameter tuple into module-owned parameter storage. */
static bool convert_tuple_type(BinaryenType type, WasmValueType **values, size_t *count, Diagnostics *diagnostics,
                               const DecodeContext *context) {
  BinaryenIndex arity = BinaryenTypeArity(type), index;
  BinaryenType *expanded;
  WasmValueType *converted;

  *values = NULL;
  *count = 0;
  if (arity == 0)
    return true;
  expanded = calloc(arity, sizeof(*expanded));
  converted = calloc(arity, sizeof(*converted));
  if (expanded == NULL || converted == NULL) {
    free(expanded);
    free(converted);
    function_error(diagnostics, context, "ran out of memory decoding parameters");
    return false;
  }
  BinaryenTypeExpand(type, expanded);
  for (index = 0; index < arity; ++index) {
    converted[index] = convert_type(expanded[index]);
    if (converted[index] == WASM_VALUE_OTHER) {
      function_error(diagnostics, context, "has unsupported parameter type %s", binaryen_type_name(expanded[index]));
      free(expanded);
      free(converted);
      return false;
    }
  }
  free(expanded);
  *values = converted;
  *count = arity;
  return true;
}

/* Allocates an expression and records its stable diagnostic path. */
static WasmExpr *new_expression(WasmExprKind kind, const char *opcode, const char *path, Diagnostics *diagnostics) {
  WasmExpr *expression = calloc(1, sizeof(*expression));
  if (expression == NULL)
    diagnostics_error(diagnostics, "out of memory while reading Wasm expression");
  else {
    expression->kind = kind;
    expression->opcode = opcode;
    expression->path = copy_string(path);
    if (expression->path == NULL) {
      diagnostics_error(diagnostics, "out of memory while recording Wasm expression path");
      free(expression);
      expression = NULL;
    }
  }
  return expression;
}

/* Allocates the child-pointer array owned by one decoded expression. */
static bool allocate_children(WasmExpr *expression, size_t count, Diagnostics *diagnostics) {
  expression->child_count = count;
  if (count == 0)
    return true;
  expression->children = calloc(count, sizeof(*expression->children));
  if (expression->children == NULL) {
    diagnostics_error(diagnostics, "out of memory while reading Wasm expression children");
    return false;
  }
  return true;
}

static WasmExpr *convert_expression(BinaryenExpressionRef source, Diagnostics *diagnostics,
                                    const DecodeContext *context, const char *path);

static WasmExpr *convert_expression_impl(BinaryenExpressionRef source, Diagnostics *diagnostics,
                                         const DecodeContext *context, const char *path);

static WasmExpr *convert_expression(BinaryenExpressionRef source, Diagnostics *diagnostics,
                                    const DecodeContext *context, const char *path) {
  WasmExpr *expression = convert_expression_impl(source, diagnostics, context, path);
  ExpressionTags *tags = context->tags;
  if (expression == NULL || tags == NULL || context->dwarf_function == NULL)
    return expression;
  if (tags->count == tags->capacity) {
    size_t capacity = tags->capacity == 0 ? 128 : tags->capacity * 2;
    ExpressionTag *items = capacity > tags->capacity && capacity <= SIZE_MAX / sizeof(*items)
                               ? realloc(tags->items, capacity * sizeof(*items)) : NULL;
    if (items == NULL) {
      free_expression(expression);
      diagnostics_error(diagnostics, "out of memory tagging Wasm expressions for debugging");
      return NULL;
    }
    tags->items = items;
    tags->capacity = capacity;
  }
  if (tags->count < INT32_MAX) {
    tags->items[tags->count++] = (ExpressionTag){expression, context->dwarf_function->body};
    BinaryenFunctionSetDebugLocation(context->binaryen_function, source, tags->file,
                                     (BinaryenIndex)tags->count, 0);
  }
  return expression;
}

/* Builds a stable child path without requiring Wasm byte offsets or DWARF. */
static WasmExpr *convert_child(BinaryenExpressionRef source, Diagnostics *diagnostics, const DecodeContext *context,
                               const char *parent_path, size_t child_index) {
  char path[128];
  snprintf(path, sizeof(path), "%s/%zu", parent_path, child_index);
  return convert_expression(source, diagnostics, context, path);
}

/* Returns a local's declared type while decoding that function's body. */
static WasmValueType decoded_local_type(const DecodeContext *context, uint32_t index) {
  const WasmFunction *function = &context->module->functions[context->function_index];
  if (index < function->param_count)
    return function->params[index];
  index -= (uint32_t)function->param_count;
  return index < function->local_count ? function->locals[index] : WASM_VALUE_OTHER;
}

/* Matches Zig's two-i32 aggregate packing form without exposing an i64 value.
 */
static bool packed_i64_words(BinaryenExpressionRef source, BinaryenExpressionRef *high, BinaryenExpressionRef *low) {
  BinaryenExpressionRef shifted, shift_amount, extended_high;
  if (BinaryenExpressionGetId(source) != BinaryenBinaryId() || BinaryenBinaryGetOp(source) != BinaryenOrInt64())
    return false;

  shifted = BinaryenBinaryGetLeft(source);
  if (BinaryenExpressionGetId(shifted) != BinaryenBinaryId() || BinaryenBinaryGetOp(shifted) != BinaryenShlInt64())
    return false;
  extended_high = BinaryenBinaryGetLeft(shifted);
  shift_amount = BinaryenBinaryGetRight(shifted);
  if (BinaryenExpressionGetId(extended_high) != BinaryenUnaryId() ||
      BinaryenUnaryGetOp(extended_high) != BinaryenExtendUInt32() ||
      BinaryenExpressionGetId(shift_amount) != BinaryenConstId() ||
      BinaryenExpressionGetType(shift_amount) != BinaryenTypeInt64() || BinaryenConstGetValueI64(shift_amount) != 32)
    return false;

  *low = BinaryenBinaryGetRight(source);
  if (BinaryenExpressionGetId(*low) != BinaryenUnaryId() || BinaryenUnaryGetOp(*low) != BinaryenExtendUInt32())
    return false;
  *high = BinaryenUnaryGetValue(extended_high);
  *low = BinaryenUnaryGetValue(*low);
  return true;
}

/* Keeps the old compact two-word initializer only when it is statically safe.
 * All other i64 stores use the general pair-value path, including unaligned
 * and dynamically addressed stores whose validity must be checked at runtime. */
static bool compact_i64_const_store(const DecodeContext *context, BinaryenExpressionRef store,
                                    BinaryenExpressionRef value) {
  BinaryenExpressionRef pointer = BinaryenStoreGetPtr(store);
  uint64_t address, memory_bytes;
  if (BinaryenExpressionGetId(value) != BinaryenConstId() ||
      BinaryenExpressionGetType(value) != BinaryenTypeInt64() ||
      BinaryenExpressionGetId(pointer) != BinaryenConstId() ||
      BinaryenExpressionGetType(pointer) != BinaryenTypeInt32() ||
      BinaryenStoreGetAlign(store) < 4)
    return false;
  address = (uint64_t)(uint32_t)BinaryenConstGetValueI32(pointer) + BinaryenStoreGetOffset(store);
  memory_bytes = (uint64_t)context->module->memory_initial_pages * 65536u;
  return (address & 3u) == 0 && address + 8 <= memory_bytes;
}

/* Names the Binaryen unary operations that can reach the restricted frontend.
 */
/* Returns a diagnostic opcode name for one Binaryen unary operation. */
static const char *unary_opcode(BinaryenOp op) {
  if (op == BinaryenEqZInt32())
    return "i32.eqz";
  if (op == BinaryenEqZInt64())
    return "i64.eqz";
  if (op == BinaryenWrapInt64())
    return "i32.wrap_i64";
  if (op == BinaryenExtendSInt32())
    return "i64.extend_i32_s";
  if (op == BinaryenExtendUInt32())
    return "i64.extend_i32_u";
  if (op == BinaryenExtendS8Int32())
    return "i32.extend8_s";
  if (op == BinaryenExtendS16Int32())
    return "i32.extend16_s";
  if (op == BinaryenConvertSInt32ToFloat32())
    return "f32.convert_i32_s";
  if (op == BinaryenConvertUInt32ToFloat32())
    return "f32.convert_i32_u";
  if (op == BinaryenTruncSFloat32ToInt32())
    return "i32.trunc_f32_s";
  if (op == BinaryenTruncSatSFloat32ToInt32())
    return "i32.trunc_sat_f32_s";
  if (op == BinaryenReinterpretFloat32())
    return "i32.reinterpret_f32";
  if (op == BinaryenReinterpretInt32())
    return "f32.reinterpret_i32";
  if (op == BinaryenNegFloat32())
    return "f32.neg";
  if (op == BinaryenAbsFloat32())
    return "f32.abs";
  if (op == BinaryenFloorFloat32())
    return "f32.floor";
  if (op == BinaryenCeilFloat32())
    return "f32.ceil";
  if (op == BinaryenTruncFloat32())
    return "f32.trunc";
  if (op == BinaryenNearestFloat32())
    return "f32.nearest";
  if (op == BinaryenSqrtFloat32())
    return "f32.sqrt";
  if (op == BinaryenClzInt32())
    return "i32.clz";
  if (op == BinaryenCtzInt32())
    return "i32.ctz";
  if (op == BinaryenPopcntInt32())
    return "i32.popcnt";
  if (op == BinaryenClzInt64())
    return "i64.clz";
  if (op == BinaryenCtzInt64())
    return "i64.ctz";
  if (op == BinaryenPopcntInt64())
    return "i64.popcnt";
  return "unknown unary operation";
}

/* Names common Binaryen binary operations, including unsupported ones. */
/* Returns a diagnostic opcode name for one Binaryen binary operation. */
static const char *binary_opcode(BinaryenOp op) {
  if (op == BinaryenAddInt32())
    return "i32.add";
  if (op == BinaryenSubInt32())
    return "i32.sub";
  if (op == BinaryenMulInt32())
    return "i32.mul";
  if (op == BinaryenDivSInt32())
    return "i32.div_s";
  if (op == BinaryenDivUInt32())
    return "i32.div_u";
  if (op == BinaryenRemSInt32())
    return "i32.rem_s";
  if (op == BinaryenRemUInt32())
    return "i32.rem_u";
  if (op == BinaryenAndInt32())
    return "i32.and";
  if (op == BinaryenOrInt32())
    return "i32.or";
  if (op == BinaryenXorInt32())
    return "i32.xor";
  if (op == BinaryenShlInt32())
    return "i32.shl";
  if (op == BinaryenShrUInt32())
    return "i32.shr_u";
  if (op == BinaryenShrSInt32())
    return "i32.shr_s";
  if (op == BinaryenRotLInt32())
    return "i32.rotl";
  if (op == BinaryenRotRInt32())
    return "i32.rotr";
  if (op == BinaryenEqInt32())
    return "i32.eq";
  if (op == BinaryenNeInt32())
    return "i32.ne";
  if (op == BinaryenLtSInt32())
    return "i32.lt_s";
  if (op == BinaryenLtUInt32())
    return "i32.lt_u";
  if (op == BinaryenLeSInt32())
    return "i32.le_s";
  if (op == BinaryenLeUInt32())
    return "i32.le_u";
  if (op == BinaryenGtSInt32())
    return "i32.gt_s";
  if (op == BinaryenGtUInt32())
    return "i32.gt_u";
  if (op == BinaryenGeSInt32())
    return "i32.ge_s";
  if (op == BinaryenGeUInt32())
    return "i32.ge_u";
  if (op == BinaryenAddInt64())
    return "i64.add";
  if (op == BinaryenSubInt64())
    return "i64.sub";
  if (op == BinaryenMulInt64())
    return "i64.mul";
  if (op == BinaryenDivSInt64())
    return "i64.div_s";
  if (op == BinaryenAndInt64())
    return "i64.and";
  if (op == BinaryenOrInt64())
    return "i64.or";
  if (op == BinaryenXorInt64())
    return "i64.xor";
  if (op == BinaryenShlInt64())
    return "i64.shl";
  if (op == BinaryenShrUInt64())
    return "i64.shr_u";
  if (op == BinaryenShrSInt64())
    return "i64.shr_s";
  if (op == BinaryenRotLInt64())
    return "i64.rotl";
  if (op == BinaryenRotRInt64())
    return "i64.rotr";
  if (op == BinaryenEqInt64())
    return "i64.eq";
  if (op == BinaryenNeInt64())
    return "i64.ne";
  if (op == BinaryenLtSInt64())
    return "i64.lt_s";
  if (op == BinaryenLtUInt64())
    return "i64.lt_u";
  if (op == BinaryenLeSInt64())
    return "i64.le_s";
  if (op == BinaryenLeUInt64())
    return "i64.le_u";
  if (op == BinaryenGtSInt64())
    return "i64.gt_s";
  if (op == BinaryenGtUInt64())
    return "i64.gt_u";
  if (op == BinaryenGeSInt64())
    return "i64.ge_s";
  if (op == BinaryenGeUInt64())
    return "i64.ge_u";
  if (op == BinaryenAddFloat32())
    return "f32.add";
  if (op == BinaryenSubFloat32())
    return "f32.sub";
  if (op == BinaryenMulFloat32())
    return "f32.mul";
  if (op == BinaryenDivFloat32())
    return "f32.div";
  if (op == BinaryenEqFloat32())
    return "f32.eq";
  if (op == BinaryenNeFloat32())
    return "f32.ne";
  if (op == BinaryenLtFloat32())
    return "f32.lt";
  if (op == BinaryenLeFloat32())
    return "f32.le";
  if (op == BinaryenGtFloat32())
    return "f32.gt";
  if (op == BinaryenGeFloat32())
    return "f32.ge";
  if (op == BinaryenMinFloat32())
    return "f32.min";
  if (op == BinaryenMaxFloat32())
    return "f32.max";
  if (op == BinaryenCopySignFloat32())
    return "f32.copysign";
  return "unknown binary operation";
}

/* Describes a load using its byte width, signedness, and result type. */
/* Names a Binaryen load using the width and signedness seen by the frontend. */
static const char *load_opcode(BinaryenExpressionRef source) {
  uint32_t bytes = BinaryenLoadGetBytes(source);
  bool signed_load = BinaryenLoadIsSigned(source);
  BinaryenType type = BinaryenExpressionGetType(source);
  if (type == BinaryenTypeInt64()) {
    if (bytes == 1)
      return signed_load ? "i64.load8_s" : "i64.load8_u";
    if (bytes == 2)
      return signed_load ? "i64.load16_s" : "i64.load16_u";
    if (bytes == 4)
      return signed_load ? "i64.load32_s" : "i64.load32_u";
    return "i64.load";
  }
  if (type == BinaryenTypeFloat32())
    return "f32.load";
  if (bytes == 1)
    return signed_load ? "i32.load8_s" : "i32.load8_u";
  if (bytes == 2)
    return signed_load ? "i32.load16_s" : "i32.load16_u";
  return "i32.load";
}

/* Names stores by their value type and byte width, including narrow i64
 * stores whose source value still occupies two compiler words. */
static const char *store_opcode(BinaryenExpressionRef source) {
  uint32_t bytes = BinaryenStoreGetBytes(source);
  if (BinaryenStoreGetValueType(source) == BinaryenTypeInt64()) {
    if (bytes == 1)
      return "i64.store8";
    if (bytes == 2)
      return "i64.store16";
    if (bytes == 4)
      return "i64.store32";
    return "i64.store";
  }
  if (BinaryenStoreGetValueType(source) == BinaryenTypeFloat32())
    return "f32.store";
  if (bytes == 1)
    return "i32.store8";
  if (bytes == 2)
    return "i32.store16";
  return "i32.store";
}

/* Names core expression kinds that the restricted frontend does not lower. */
/* Produces a useful opcode family name for unsupported Binaryen expressions. */
static const char *unsupported_expression_opcode(BinaryenExpressionId id) {
  if (id == BinaryenNopId())
    return "nop";
  if (id == BinaryenCallIndirectId())
    return "call_indirect";
  if (id == BinaryenGlobalGetId())
    return "global.get";
  if (id == BinaryenGlobalSetId())
    return "global.set";
  if (id == BinaryenMemoryInitId())
    return "memory.init";
  if (id == BinaryenDataDropId())
    return "data.drop";
  if (id == BinaryenMemoryCopyId())
    return "memory.copy";
  if (id == BinaryenMemoryFillId())
    return "memory.fill";
  if (id == BinaryenMemorySizeId())
    return "memory.size";
  if (id == BinaryenMemoryGrowId())
    return "memory.grow";
  if (id == BinaryenRefNullId())
    return "ref.null";
  if (id == BinaryenRefFuncId())
    return "ref.func";
  if (id == BinaryenTableGetId())
    return "table.get";
  if (id == BinaryenTableSetId())
    return "table.set";
  return "unknown expression";
}

/* Converts one Binaryen expression recursively into a compiler-owned tree. */
static WasmExpr *convert_expression_impl(BinaryenExpressionRef source, Diagnostics *diagnostics,
                                    const DecodeContext *context, const char *path) {
  BinaryenExpressionId id;
  WasmExpr *expression;
  BinaryenIndex index;
  if (source == NULL) {
    expression_error(diagnostics, context, "missing expression", path, "expression is missing");
    return NULL;
  }
  id = BinaryenExpressionGetId(source);
  if (id == BinaryenNopId())
    return new_expression(WASM_EXPR_NOP, "nop", path, diagnostics);
  if (id == BinaryenBlockId()) {
    expression = new_expression(WASM_EXPR_BLOCK, "block", path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->name = copy_string(BinaryenBlockGetName(source));
    expression->value_type = convert_type(BinaryenExpressionGetType(source));
    if (!allocate_children(expression, BinaryenBlockGetNumChildren(source), diagnostics))
      goto fail;
    for (index = 0; index < expression->child_count; ++index) {
      expression->children[index] =
          convert_child(BinaryenBlockGetChildAt(source, index), diagnostics, context, path, index);
      if (expression->children[index] == NULL)
        goto fail;
    }
    return expression;
  }
  if (id == BinaryenLoopId()) {
    BinaryenType loop_type;
    expression = new_expression(WASM_EXPR_LOOP, "loop", path, diagnostics);
    if (expression == NULL)
      return NULL;
    loop_type = BinaryenExpressionGetType(source);
    expression->value_type = loop_type == BinaryenTypeNone() || loop_type == BinaryenTypeUnreachable()
                                 ? WASM_VALUE_NONE
                                 : convert_type(loop_type);
    expression->name = copy_string(BinaryenLoopGetName(source));
    if (expression->name == NULL) {
      expression_error(diagnostics, context, expression->opcode, path, "loop has no target name");
      goto fail;
    }
    if (!allocate_children(expression, 1, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenLoopGetBody(source), diagnostics, context, path, 0);
    if (expression->children[0] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenBreakId()) {
    expression = new_expression(WASM_EXPR_BR, "br", path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->name = copy_string(BinaryenBreakGetName(source));
    if (expression->name == NULL) {
      expression_error(diagnostics, context, expression->opcode, path, "branch has no target");
      goto fail;
    }
    if (BinaryenBreakGetValue(source) != NULL && !allocate_children(expression,
        BinaryenBreakGetCondition(source) == NULL ? 1 : 2, diagnostics))
      goto fail;
    if (BinaryenBreakGetValue(source) != NULL) {
      expression->children[0] = convert_child(BinaryenBreakGetValue(source), diagnostics, context, path, 0);
      if (expression->children[0] == NULL)
        goto fail;
    }
    if (BinaryenBreakGetCondition(source) != NULL) {
      expression->kind = WASM_EXPR_BR_IF;
      expression->opcode = "br_if";
      if (expression->child_count == 0 && !allocate_children(expression, 1, diagnostics))
        goto fail;
      index = expression->child_count == 2 ? 1 : 0;
      expression->children[index] = convert_child(BinaryenBreakGetCondition(source), diagnostics, context, path, index);
      if (expression->children[index] == NULL)
        goto fail;
    }
    return expression;
  }
  if (id == BinaryenSwitchId()) {
    BinaryenExpressionRef condition;
    expression = new_expression(WASM_EXPR_BR_TABLE, "br_table", path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->name = copy_string(BinaryenSwitchGetDefaultName(source));
    if (expression->name == NULL) {
      expression_error(diagnostics, context, expression->opcode, path, "br_table has no default target");
      goto fail;
    }
    if (BinaryenSwitchGetValue(source) != NULL) {
      expression_error(diagnostics, context, expression->opcode, path,
                       "value-carrying br_table branches are unsupported");
      goto fail;
    }
    condition = BinaryenSwitchGetCondition(source);
    if (BinaryenExpressionGetType(condition) != BinaryenTypeInt32()) {
      expression_error(diagnostics, context, expression->opcode, path, "br_table selector must be i32");
      goto fail;
    }
    expression->branch_target_count = BinaryenSwitchGetNumNames(source);
    if (expression->branch_target_count != 0) {
      expression->branch_targets = calloc(expression->branch_target_count, sizeof(*expression->branch_targets));
      if (expression->branch_targets == NULL) {
        diagnostics_error(diagnostics, "out of memory decoding br_table");
        goto fail;
      }
      for (index = 0; index < expression->branch_target_count; ++index) {
        expression->branch_targets[index] = copy_string(BinaryenSwitchGetNameAt(source, index));
        if (expression->branch_targets[index] == NULL) {
          expression_error(diagnostics, context, expression->opcode, path, "br_table case has no target");
          goto fail;
        }
      }
    }
    if (!allocate_children(expression, 1, diagnostics))
      goto fail;
    expression->children[0] = convert_child(condition, diagnostics, context, path, 0);
    if (expression->children[0] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenCallId()) {
    expression = new_expression(WASM_EXPR_CALL, "call", path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->name = copy_string(BinaryenCallGetTarget(source));
    if (expression->name == NULL || !allocate_children(expression, BinaryenCallGetNumOperands(source), diagnostics))
      goto fail;
    for (index = 0; index < expression->child_count; ++index) {
      expression->children[index] =
          convert_child(BinaryenCallGetOperandAt(source, index), diagnostics, context, path, index);
      if (expression->children[index] == NULL)
        goto fail;
    }
    return expression;
  }
  if (id == BinaryenCallIndirectId()) {
    BinaryenExpressionRef target = BinaryenCallIndirectGetTarget(source);
    BinaryenType results = BinaryenCallIndirectGetResults(source);
    size_t operand_count = BinaryenCallIndirectGetNumOperands(source);
    expression = new_expression(WASM_EXPR_CALL_INDIRECT, "call_indirect", path, diagnostics);
    if (expression == NULL)
      return NULL;
    if (BinaryenCallIndirectIsReturn(source)) {
      expression_error(diagnostics, context, expression->opcode, path, "tail call_indirect is unsupported");
      goto fail;
    }
    expression->name = copy_string(BinaryenCallIndirectGetTable(source));
    if (expression->name == NULL ||
        !convert_tuple_type(BinaryenCallIndirectGetParams(source), &expression->signature_params,
                            &expression->signature_param_count, diagnostics, context))
      goto fail;
    expression->signature_result = convert_type(results);
    expression->value_type = expression->signature_result;
    if (expression->signature_result == WASM_VALUE_OTHER) {
      expression_error(diagnostics, context, expression->opcode, path, "unsupported indirect-call result type %s",
                       binaryen_type_name(results));
      goto fail;
    }
    if (operand_count != expression->signature_param_count) {
      expression_error(diagnostics, context, expression->opcode, path,
                       "indirect-call operand count does not match its declared type");
      goto fail;
    }
    if (BinaryenExpressionGetType(target) != BinaryenTypeInt32()) {
      expression_error(diagnostics, context, expression->opcode, path, "table index must be i32");
      goto fail;
    }
    if (!allocate_children(expression, operand_count + 1, diagnostics))
      goto fail;
    for (index = 0; index < operand_count; ++index) {
      expression->children[index] =
          convert_child(BinaryenCallIndirectGetOperandAt(source, index), diagnostics, context, path, index);
      if (expression->children[index] == NULL)
        goto fail;
    }
    expression->children[operand_count] = convert_child(target, diagnostics, context, path, operand_count);
    if (expression->children[operand_count] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenConstId()) {
    if (BinaryenExpressionGetType(source) == BinaryenTypeInt32()) {
      expression = new_expression(WASM_EXPR_I32_CONST, "i32.const", path, diagnostics);
      if (expression != NULL)
        expression->i32_value = BinaryenConstGetValueI32(source);
      return expression;
    }
    if (BinaryenExpressionGetType(source) == BinaryenTypeFloat32()) {
      expression = new_expression(WASM_EXPR_F32_CONST, "f32.const", path, diagnostics);
      if (expression != NULL)
        expression->f32_value = BinaryenConstGetValueF32(source);
      return expression;
    }
    if (BinaryenExpressionGetType(source) == BinaryenTypeInt64()) {
      expression = new_expression(WASM_EXPR_I64_CONST, "i64.const", path, diagnostics);
      if (expression != NULL) {
        expression->i64_value = (uint64_t)BinaryenConstGetValueI64(source);
        expression->value_type = WASM_VALUE_I64;
      }
      return expression;
    }
    expression_error(diagnostics, context,
                     BinaryenExpressionGetType(source) == BinaryenTypeInt64() ? "i64.const" : "const", path,
                     "unsupported constant type");
    return NULL;
  }
  if (id == BinaryenUnreachableId())
    return new_expression(WASM_EXPR_UNREACHABLE, "unreachable", path, diagnostics);
  if (id == BinaryenIfId()) {
    BinaryenType result_type = BinaryenExpressionGetType(source);
    expression = new_expression(WASM_EXPR_IF, "if", path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->value_type = result_type == BinaryenTypeNone() || result_type == BinaryenTypeUnreachable()
                                 ? WASM_VALUE_NONE
                                 : convert_type(result_type);
    if (expression->value_type != WASM_VALUE_NONE && expression->value_type != WASM_VALUE_I32 &&
        expression->value_type != WASM_VALUE_F32) {
      expression_error(diagnostics, context, expression->opcode, path,
                       "value-producing if supports only i32 and f32 results");
      goto fail;
    }
    if (expression->value_type != WASM_VALUE_NONE && BinaryenIfGetIfFalse(source) == NULL) {
      expression_error(diagnostics, context, expression->opcode, path, "value-producing if requires an else arm");
      goto fail;
    }
    if (!allocate_children(expression, BinaryenIfGetIfFalse(source) == NULL ? 2 : 3, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenIfGetCondition(source), diagnostics, context, path, 0);
    expression->children[1] = convert_child(BinaryenIfGetIfTrue(source), diagnostics, context, path, 1);
    if (expression->children[0] == NULL || expression->children[1] == NULL)
      goto fail;
    if (expression->child_count == 3) {
      expression->children[2] = convert_child(BinaryenIfGetIfFalse(source), diagnostics, context, path, 2);
      if (expression->children[2] == NULL)
        goto fail;
    }
    return expression;
  }
  if (id == BinaryenLocalGetId()) {
    expression = new_expression(WASM_EXPR_LOCAL_GET, "local.get", path, diagnostics);
    if (expression != NULL)
      expression->index = BinaryenLocalGetGetIndex(source);
    return expression;
  }
  if (id == BinaryenLocalSetId()) {
    expression = new_expression(WASM_EXPR_LOCAL_SET, "local.set", path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->index = BinaryenLocalSetGetIndex(source);
    expression->is_tee = BinaryenLocalSetIsTee(source);
    if (expression->is_tee)
      expression->opcode = "local.tee";
    if (!allocate_children(expression, 1, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenLocalSetGetValue(source), diagnostics, context, path, 0);
    if (expression->children[0] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenGlobalGetId()) {
    const char *name = BinaryenGlobalGetGetName(source);
    bool is_stack_pointer =
        context->module->stack_pointer_global_is_valid && strcmp(name, context->module->stack_pointer_name) == 0;
    expression = new_expression(is_stack_pointer ? WASM_EXPR_STACK_POINTER_GET : WASM_EXPR_GLOBAL_GET, "global.get",
                                path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->name = copy_string(name);
    if (expression->name == NULL)
      goto fail;
    expression->value_type = convert_type(BinaryenExpressionGetType(source));
    return expression;
  }
  if (id == BinaryenGlobalSetId()) {
    const char *name = BinaryenGlobalSetGetName(source);
    bool is_stack_pointer =
        context->module->stack_pointer_global_is_valid && strcmp(name, context->module->stack_pointer_name) == 0;
    expression = new_expression(is_stack_pointer ? WASM_EXPR_STACK_POINTER_SET : WASM_EXPR_GLOBAL_SET, "global.set",
                                path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->name = copy_string(name);
    if (expression->name == NULL || !allocate_children(expression, 1, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenGlobalSetGetValue(source), diagnostics, context, path, 0);
    if (expression->children[0] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenLoadId()) {
    expression = new_expression(WASM_EXPR_LOAD, load_opcode(source), path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->bytes = BinaryenLoadGetBytes(source);
    expression->value_type = convert_type(BinaryenExpressionGetType(source));
    expression->offset = BinaryenLoadGetOffset(source);
    expression->align = BinaryenLoadGetAlign(source);
    expression->is_signed = BinaryenLoadIsSigned(source);
    if (!allocate_children(expression, 1, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenLoadGetPtr(source), diagnostics, context, path, 0);
    if (expression->children[0] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenStoreId()) {
    expression = new_expression(WASM_EXPR_STORE, store_opcode(source), path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->bytes = BinaryenStoreGetBytes(source);
    expression->value_type = convert_type(BinaryenStoreGetValueType(source));
    expression->offset = BinaryenStoreGetOffset(source);
    expression->align = BinaryenStoreGetAlign(source);
    if (expression->bytes == 8) {
      BinaryenExpressionRef stored_value = BinaryenStoreGetValue(source);
      BinaryenExpressionRef packed_high, packed_low;
      if (BinaryenExpressionGetId(stored_value) == BinaryenLocalSetId() && BinaryenLocalSetIsTee(stored_value) &&
          BinaryenExpressionGetType(stored_value) == BinaryenTypeInt64() &&
          decoded_local_type(context, BinaryenLocalSetGetIndex(stored_value)) == WASM_VALUE_I64) {
        BinaryenExpressionRef loaded = BinaryenLocalSetGetValue(stored_value);
        if (BinaryenExpressionGetId(loaded) == BinaryenLoadId() &&
            BinaryenExpressionGetType(loaded) == BinaryenTypeInt64() && BinaryenLoadGetBytes(loaded) == 8) {
          /* Zig's observable aggregate copy holds this exact loaded
           * pair in a local before storing and extracting its words. */
          expression->kind = WASM_EXPR_I64_LOAD_STORE_LOCAL_TEE;
          expression->index = BinaryenLocalSetGetIndex(stored_value);
          expression->source_offset = BinaryenLoadGetOffset(loaded);
          if (!allocate_children(expression, 2, diagnostics))
            goto fail;
          expression->children[0] = convert_child(BinaryenStoreGetPtr(source), diagnostics, context, path, 0);
          expression->children[1] = convert_child(BinaryenLoadGetPtr(loaded), diagnostics, context, path, 1);
          if (expression->children[0] == NULL || expression->children[1] == NULL)
            goto fail;
          return expression;
        }
      }
      if (BinaryenStoreGetValueType(source) == BinaryenTypeInt64() &&
          BinaryenExpressionGetId(stored_value) == BinaryenLoadId() && BinaryenLoadGetBytes(stored_value) == 8) {
        /* Zig uses an i64 load/store pair as an eight-byte aggregate
         * transport. Keep it separate from general i64 values. */
        expression->kind = WASM_EXPR_I64_LOAD_STORE;
        expression->source_offset = BinaryenLoadGetOffset(stored_value);
        if (!allocate_children(expression, 2, diagnostics))
          goto fail;
        expression->children[0] = convert_child(BinaryenStoreGetPtr(source), diagnostics, context, path, 0);
        expression->children[1] = convert_child(BinaryenLoadGetPtr(stored_value), diagnostics, context, path, 1);
        if (expression->children[0] == NULL || expression->children[1] == NULL)
          goto fail;
        return expression;
      }
      if (BinaryenStoreGetValueType(source) == BinaryenTypeInt64() &&
          packed_i64_words(stored_value, &packed_high, &packed_low)) {
        /* Zig represents a computed two-i32 aggregate as a zero-extend,
         * high-word shift, and OR immediately consumed by i64.store. */
        expression->kind = WASM_EXPR_I64_PACKED_I32_STORE;
        if (!allocate_children(expression, 3, diagnostics))
          goto fail;
        expression->children[0] = convert_child(BinaryenStoreGetPtr(source), diagnostics, context, path, 0);
        expression->children[1] = convert_child(packed_high, diagnostics, context, path, 1);
        expression->children[2] = convert_child(packed_low, diagnostics, context, path, 2);
        if (expression->children[0] == NULL || expression->children[1] == NULL || expression->children[2] == NULL)
          goto fail;
        return expression;
      }
      /* Preserve the established direct constant form because its compact
       * target lowering is useful, but let all other i64 stores enter the
       * general two-word value path below. */
      if (BinaryenStoreGetValueType(source) == BinaryenTypeInt64() &&
          compact_i64_const_store(context, source, stored_value)) {
        expression->kind = WASM_EXPR_I64_CONST_STORE;
        expression->i64_value = (uint64_t)BinaryenConstGetValueI64(stored_value);
        if (!allocate_children(expression, 1, diagnostics))
          goto fail;
        expression->children[0] = convert_child(BinaryenStoreGetPtr(source), diagnostics, context, path, 0);
        if (expression->children[0] == NULL)
          goto fail;
        return expression;
      }
      if (BinaryenStoreGetValueType(source) != BinaryenTypeInt64()) {
        expression_error(diagnostics, context, expression->opcode, path, "i64.store requires an i64 value");
        goto fail;
      }
    }
    if (!allocate_children(expression, 2, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenStoreGetPtr(source), diagnostics, context, path, 0);
    expression->children[1] = convert_child(BinaryenStoreGetValue(source), diagnostics, context, path, 1);
    if (expression->children[0] == NULL || expression->children[1] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenMemoryCopyId()) {
    expression = new_expression(WASM_EXPR_MEMORY_COPY, "memory.copy", path, diagnostics);
    if (expression == NULL || !allocate_children(expression, 3, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenMemoryCopyGetDest(source), diagnostics, context, path, 0);
    expression->children[1] = convert_child(BinaryenMemoryCopyGetSource(source), diagnostics, context, path, 1);
    expression->children[2] = convert_child(BinaryenMemoryCopyGetSize(source), diagnostics, context, path, 2);
    if (expression->children[0] == NULL || expression->children[1] == NULL || expression->children[2] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenMemoryFillId()) {
    expression = new_expression(WASM_EXPR_MEMORY_FILL, "memory.fill", path, diagnostics);
    if (expression == NULL || !allocate_children(expression, 3, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenMemoryFillGetDest(source), diagnostics, context, path, 0);
    expression->children[1] = convert_child(BinaryenMemoryFillGetValue(source), diagnostics, context, path, 1);
    expression->children[2] = convert_child(BinaryenMemoryFillGetSize(source), diagnostics, context, path, 2);
    if (expression->children[0] == NULL || expression->children[1] == NULL || expression->children[2] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenMemorySizeId()) {
    expression = new_expression(WASM_EXPR_MEMORY_SIZE, "memory.size", path, diagnostics);
    if (expression == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenMemoryGrowId()) {
    expression = new_expression(WASM_EXPR_MEMORY_GROW, "memory.grow", path, diagnostics);
    if (expression == NULL || !allocate_children(expression, 1, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenMemoryGrowGetDelta(source), diagnostics, context, path, 0);
    if (expression->children[0] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenUnaryId()) {
    BinaryenOp op = BinaryenUnaryGetOp(source);
    if (op == BinaryenWrapInt64()) {
      BinaryenExpressionRef input = BinaryenUnaryGetValue(source);
      BinaryenExpressionRef loaded = input;
      uint64_t shift = 0;
      if (BinaryenExpressionGetId(input) == BinaryenBinaryId() && BinaryenBinaryGetOp(input) == BinaryenShrUInt64()) {
        BinaryenExpressionRef amount = BinaryenBinaryGetRight(input);
        if (BinaryenExpressionGetId(amount) != BinaryenConstId() ||
            BinaryenExpressionGetType(amount) != BinaryenTypeInt64())
          loaded = NULL;
        else {
          loaded = BinaryenBinaryGetLeft(input);
          shift = (uint64_t)BinaryenConstGetValueI64(amount) & 63u;
        }
      }
      if (loaded != NULL && BinaryenExpressionGetId(loaded) == BinaryenLoadId() &&
          BinaryenExpressionGetType(loaded) == BinaryenTypeInt64() && BinaryenLoadGetBytes(loaded) == 8) {
        /* This keeps a common word extraction in the Wasm frontend;
         * it does not create a general i64 compiler value. */
        expression = new_expression(WASM_EXPR_I64_WORD_EXTRACT, "i32.wrap_i64", path, diagnostics);
        if (expression == NULL || !allocate_children(expression, 1, diagnostics))
          goto fail;
        expression->source_offset = BinaryenLoadGetOffset(loaded);
        expression->i64_value = shift;
        expression->children[0] = convert_child(BinaryenLoadGetPtr(loaded), diagnostics, context, path, 0);
        if (expression->children[0] == NULL)
          goto fail;
        return expression;
      }
      if (loaded != NULL && BinaryenExpressionGetId(loaded) == BinaryenLocalGetId() &&
          BinaryenExpressionGetType(loaded) == BinaryenTypeInt64() &&
          decoded_local_type(context, BinaryenLocalGetGetIndex(loaded)) == WASM_VALUE_I64) {
        /* This consumes only a compiler-owned two-word i64 local. */
        expression = new_expression(WASM_EXPR_I64_LOCAL_WORD_EXTRACT, "i32.wrap_i64", path, diagnostics);
        if (expression == NULL)
          goto fail;
        expression->index = BinaryenLocalGetGetIndex(loaded);
        expression->i64_value = shift;
        return expression;
      }
      if (loaded != NULL && BinaryenExpressionGetId(loaded) == BinaryenLocalSetId() && BinaryenLocalSetIsTee(loaded) &&
          BinaryenExpressionGetType(loaded) == BinaryenTypeInt64() &&
          decoded_local_type(context, BinaryenLocalSetGetIndex(loaded)) == WASM_VALUE_I64) {
        BinaryenExpressionRef load = BinaryenLocalSetGetValue(loaded);
        if (BinaryenExpressionGetId(load) == BinaryenLoadId() &&
            BinaryenExpressionGetType(load) == BinaryenTypeInt64() && BinaryenLoadGetBytes(load) == 8) {
          /* Zig seeds a pair local while extracting its first
           * computed field. Keep the pair as two frame words. */
          expression = new_expression(WASM_EXPR_I64_LOCAL_TEE_WORD_EXTRACT, "i32.wrap_i64", path, diagnostics);
          if (expression == NULL || !allocate_children(expression, 1, diagnostics))
            goto fail;
          expression->index = BinaryenLocalSetGetIndex(loaded);
          expression->source_offset = BinaryenLoadGetOffset(load);
          expression->i64_value = shift;
          expression->children[0] = convert_child(BinaryenLoadGetPtr(load), diagnostics, context, path, 0);
          if (expression->children[0] == NULL)
            goto fail;
          return expression;
        }
      }
    }
    expression = new_expression(WASM_EXPR_UNARY, unary_opcode(op), path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->value_type = convert_type(BinaryenExpressionGetType(source));
    expression->unary_op = op == BinaryenEqZInt32()                  ? WASM_UNARY_EQZ
                           : op == BinaryenEqZInt64()                ? WASM_UNARY_I64_EQZ
                           : op == BinaryenPopcntInt32()             ? WASM_UNARY_I32_POPCNT
                           : op == BinaryenClzInt32()                ? WASM_UNARY_I32_CLZ
                           : op == BinaryenCtzInt32()                ? WASM_UNARY_I32_CTZ
                           : op == BinaryenPopcntInt64()             ? WASM_UNARY_I64_POPCNT
                           : op == BinaryenClzInt64()                ? WASM_UNARY_I64_CLZ
                           : op == BinaryenCtzInt64()                ? WASM_UNARY_I64_CTZ
                           : op == BinaryenWrapInt64()               ? WASM_UNARY_I32_WRAP_I64
                           : op == BinaryenExtendSInt32()            ? WASM_UNARY_I64_EXTEND_I32_S
                           : op == BinaryenExtendUInt32()            ? WASM_UNARY_I64_EXTEND_I32_U
                           : op == BinaryenExtendS8Int32()           ? WASM_UNARY_EXTEND8_S
                           : op == BinaryenExtendS16Int32()          ? WASM_UNARY_EXTEND16_S
                           : op == BinaryenConvertSInt32ToFloat32()  ? WASM_UNARY_CONVERT_I32_S_TO_F32
                           : op == BinaryenConvertUInt32ToFloat32()  ? WASM_UNARY_CONVERT_I32_U_TO_F32
                           : op == BinaryenTruncSFloat32ToInt32()    ? WASM_UNARY_TRUNC_F32_TO_I32
                           : op == BinaryenTruncSatSFloat32ToInt32() ? WASM_UNARY_TRUNC_SAT_F32_TO_I32
                           : op == BinaryenReinterpretFloat32()      ? WASM_UNARY_REINTERPRET_F32_TO_I32
                           : op == BinaryenReinterpretInt32()        ? WASM_UNARY_REINTERPRET_I32_TO_F32
                           : op == BinaryenNegFloat32()              ? WASM_UNARY_F32_NEG
                           : op == BinaryenAbsFloat32()              ? WASM_UNARY_F32_ABS
                           : op == BinaryenFloorFloat32()            ? WASM_UNARY_F32_FLOOR
                           : op == BinaryenCeilFloat32()             ? WASM_UNARY_F32_CEIL
                           : op == BinaryenTruncFloat32()            ? WASM_UNARY_F32_TRUNC
                           : op == BinaryenNearestFloat32()          ? WASM_UNARY_F32_NEAREST
                                                                     : WASM_UNARY_OTHER;
    if (!allocate_children(expression, 1, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenUnaryGetValue(source), diagnostics, context, path, 0);
    if (expression->children[0] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenBinaryId()) {
    BinaryenOp op = BinaryenBinaryGetOp(source);
    expression = new_expression(WASM_EXPR_BINARY, binary_opcode(op), path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->value_type = convert_type(BinaryenExpressionGetType(source));
    expression->binary_op = op == BinaryenAddInt32()     ? WASM_BINARY_ADD
                            : op == BinaryenSubInt32()   ? WASM_BINARY_SUB
                            : op == BinaryenMulInt32()   ? WASM_BINARY_MUL
                            : op == BinaryenDivSInt32()  ? WASM_BINARY_DIV_S
                            : op == BinaryenDivUInt32()  ? WASM_BINARY_DIV_U
                            : op == BinaryenRemSInt32()  ? WASM_BINARY_REM_S
                            : op == BinaryenShlInt32()   ? WASM_BINARY_SHL
                            : op == BinaryenShrSInt32()  ? WASM_BINARY_SHR_S
                            : op == BinaryenAndInt32()   ? WASM_BINARY_AND
                            : op == BinaryenXorInt32()   ? WASM_BINARY_XOR
                            : op == BinaryenEqInt32()    ? WASM_BINARY_EQ
                            : op == BinaryenNeInt32()    ? WASM_BINARY_NE
                            : op == BinaryenLtSInt32()   ? WASM_BINARY_LT_S
                            : op == BinaryenLtUInt32()   ? WASM_BINARY_LT_U
                            : op == BinaryenGtSInt32()   ? WASM_BINARY_GT_S
                            : op == BinaryenGtUInt32()   ? WASM_BINARY_GT_U
                            : op == BinaryenGeSInt32()   ? WASM_BINARY_GE_S
                            : op == BinaryenGeUInt32()   ? WASM_BINARY_GE_U
                            : op == BinaryenLeSInt32()   ? WASM_BINARY_LE_S
                            : op == BinaryenLeUInt32()   ? WASM_BINARY_LE_U
                            : op == BinaryenOrInt32()    ? WASM_BINARY_OR
                            : op == BinaryenRemUInt32()  ? WASM_BINARY_REM_U
                            : op == BinaryenShrUInt32()  ? WASM_BINARY_SHR_U
                            : op == BinaryenRotLInt32()  ? WASM_BINARY_ROTL
                            : op == BinaryenRotRInt32()  ? WASM_BINARY_ROTR
                            : op == BinaryenAddInt64()   ? WASM_BINARY_I64_ADD
                            : op == BinaryenSubInt64()   ? WASM_BINARY_I64_SUB
                            : op == BinaryenMulInt64()   ? WASM_BINARY_I64_MUL
                            : op == BinaryenAndInt64()   ? WASM_BINARY_I64_AND
                            : op == BinaryenOrInt64()    ? WASM_BINARY_I64_OR
                            : op == BinaryenXorInt64()   ? WASM_BINARY_I64_XOR
                            : op == BinaryenShlInt64()   ? WASM_BINARY_I64_SHL
                            : op == BinaryenShrUInt64()  ? WASM_BINARY_I64_SHR_U
                            : op == BinaryenShrSInt64()  ? WASM_BINARY_I64_SHR_S
                            : op == BinaryenRotLInt64()  ? WASM_BINARY_I64_ROTL
                            : op == BinaryenRotRInt64()  ? WASM_BINARY_I64_ROTR
                            : op == BinaryenEqInt64()    ? WASM_BINARY_I64_EQ
                            : op == BinaryenNeInt64()    ? WASM_BINARY_I64_NE
                            : op == BinaryenLtSInt64()   ? WASM_BINARY_I64_LT_S
                            : op == BinaryenLtUInt64()   ? WASM_BINARY_I64_LT_U
                            : op == BinaryenLeSInt64()   ? WASM_BINARY_I64_LE_S
                            : op == BinaryenLeUInt64()   ? WASM_BINARY_I64_LE_U
                            : op == BinaryenGtSInt64()   ? WASM_BINARY_I64_GT_S
                            : op == BinaryenGtUInt64()   ? WASM_BINARY_I64_GT_U
                            : op == BinaryenGeSInt64()   ? WASM_BINARY_I64_GE_S
                            : op == BinaryenGeUInt64()   ? WASM_BINARY_I64_GE_U
                            : op == BinaryenAddFloat32() ? WASM_BINARY_F32_ADD
                            : op == BinaryenSubFloat32() ? WASM_BINARY_F32_SUB
                            : op == BinaryenEqFloat32()  ? WASM_BINARY_F32_EQ
                            : op == BinaryenNeFloat32()  ? WASM_BINARY_F32_NE
                            : op == BinaryenLeFloat32()  ? WASM_BINARY_F32_LE
                            : op == BinaryenLtFloat32()  ? WASM_BINARY_F32_LT
                            : op == BinaryenMulFloat32() ? WASM_BINARY_F32_MUL
                            : op == BinaryenDivFloat32() ? WASM_BINARY_F32_DIV
                            : op == BinaryenGtFloat32()  ? WASM_BINARY_F32_GT
                            : op == BinaryenGeFloat32()  ? WASM_BINARY_F32_GE
                            : op == BinaryenMinFloat32() ? WASM_BINARY_F32_MIN
                            : op == BinaryenMaxFloat32() ? WASM_BINARY_F32_MAX
                            : op == BinaryenCopySignFloat32() ? WASM_BINARY_F32_COPYSIGN
                                                         : WASM_BINARY_OTHER;
    if (!allocate_children(expression, 2, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenBinaryGetLeft(source), diagnostics, context, path, 0);
    expression->children[1] = convert_child(BinaryenBinaryGetRight(source), diagnostics, context, path, 1);
    if (expression->children[0] == NULL || expression->children[1] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenSelectId()) {
    expression = new_expression(WASM_EXPR_SELECT, "select", path, diagnostics);
    if (expression == NULL)
      return NULL;
    expression->value_type = convert_type(BinaryenExpressionGetType(source));
    if (expression->value_type != WASM_VALUE_I32 && expression->value_type != WASM_VALUE_F32 &&
        expression->value_type != WASM_VALUE_I64) {
      expression_error(diagnostics, context, expression->opcode, path, "unsupported select result type");
      goto fail;
    }
    /* Preserve Wasm evaluation order: first value, second value, condition. */
    if (!allocate_children(expression, 3, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenSelectGetIfTrue(source), diagnostics, context, path, 0);
    expression->children[1] = convert_child(BinaryenSelectGetIfFalse(source), diagnostics, context, path, 1);
    expression->children[2] = convert_child(BinaryenSelectGetCondition(source), diagnostics, context, path, 2);
    if (expression->children[0] == NULL || expression->children[1] == NULL || expression->children[2] == NULL)
      goto fail;
    return expression;
  }
  if (id == BinaryenReturnId()) {
    expression = new_expression(WASM_EXPR_RETURN, "return", path, diagnostics);
    if (expression == NULL)
      return NULL;
    if (BinaryenReturnGetValue(source) != NULL) {
      if (!allocate_children(expression, 1, diagnostics))
        goto fail;
      expression->children[0] = convert_child(BinaryenReturnGetValue(source), diagnostics, context, path, 0);
      if (expression->children[0] == NULL)
        goto fail;
    }
    return expression;
  }
  if (id == BinaryenDropId()) {
    expression = new_expression(WASM_EXPR_DROP, "drop", path, diagnostics);
    if (expression == NULL)
      return NULL;
    if (!allocate_children(expression, 1, diagnostics))
      goto fail;
    expression->children[0] = convert_child(BinaryenDropGetValue(source), diagnostics, context, path, 0);
    if (expression->children[0] == NULL)
      goto fail;
    return expression;
  }
  expression_error(diagnostics, context, unsupported_expression_opcode(id), path, "unsupported Wasm expression kind %u",
                   (unsigned)id);
  return NULL;
fail:
  free_expression(expression);
  return NULL;
}

/* Reads the original Wasm bytes for metadata Binaryen does not expose directly.
 */
static bool read_file(const char *path, char **contents, size_t *size, Diagnostics *diagnostics) {
  FILE *file = fopen(path, "rb");
  long length;
  char *buffer;
  if (file == NULL) {
    diagnostics_error(diagnostics, "cannot open input module '%s'", path);
    return false;
  }
  if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 || fseek(file, 0, SEEK_SET) != 0) {
    diagnostics_error(diagnostics, "cannot determine size of input module '%s'", path);
    fclose(file);
    return false;
  }
  buffer = malloc(length == 0 ? 1 : (size_t)length);
  if (buffer == NULL || (length != 0 && fread(buffer, 1, (size_t)length, file) != (size_t)length)) {
    diagnostics_error(diagnostics, "cannot read input module '%s'", path);
    free(buffer);
    fclose(file);
    return false;
  }
  fclose(file);
  *contents = buffer;
  *size = (size_t)length;
  return true;
}

/* Returns a readable name for one scalar/reference Wasm value type. */
static const char *binaryen_type_name(BinaryenType type) {
  if (type == BinaryenTypeNone())
    return "none";
  if (type == BinaryenTypeInt32())
    return "i32";
  if (type == BinaryenTypeInt64())
    return "i64";
  if (type == BinaryenTypeFloat32())
    return "f32";
  if (type == BinaryenTypeFloat64())
    return "f64";
  if (type == BinaryenTypeVec128())
    return "v128";
  if (type == BinaryenTypeFuncref())
    return "funcref";
  if (type == BinaryenTypeExternref())
    return "externref";
  if (type == BinaryenTypeUnreachable())
    return "unreachable";
  return "other";
}

/* Prints a Binaryen function parameter or result tuple without restricting it.
 */
static void print_binaryen_type_tuple(FILE *stream, BinaryenType type) {
  BinaryenIndex arity = BinaryenTypeArity(type), index;
  BinaryenType *items;
  if (arity == 0) {
    fputs("()", stream);
    return;
  }
  items = calloc(arity, sizeof(*items));
  if (items == NULL) {
    fputs("(<out of memory>)", stream);
    return;
  }
  BinaryenTypeExpand(type, items);
  fputc('(', stream);
  for (index = 0; index < arity; ++index) {
    if (index != 0)
      fputs(", ", stream);
    fputs(binaryen_type_name(items[index]), stream);
  }
  fputc(')', stream);
  free(items);
}

/* Captures original function names so DWARF survives function-removing cleanup. */
static bool bind_dwarf_function_names(BinaryenModuleRef source, WasmDwarfInfo *dwarf, Diagnostics *diagnostics) {
  BinaryenIndex index;
  size_t defined_index = 0;
  for (index = 0; index < BinaryenGetNumFunctions(source); ++index) {
    BinaryenFunctionRef function = BinaryenGetFunctionByIndex(source, index);
    const char *import_module = BinaryenFunctionImportGetModule(function);
    if (import_module != NULL && import_module[0] != '\0')
      continue;
    if (!wasm_dwarf_set_function_name(dwarf, defined_index++, BinaryenFunctionGetName(function), diagnostics))
      return false;
  }
  return true;
}

/* Writes an intentionally non-validating Binaryen module inventory for users.
 */
bool wasm_module_report_profile(const char *path, FILE *stream, Diagnostics *diagnostics) {
  char *contents = NULL, *filtered = NULL, *text = NULL;
  size_t size = 0, filtered_size = 0;
  BinaryenModuleRef source = NULL;
  BinaryenIndex index, import_count = 0;
  size_t defined_index = 0;
  WasmDwarfInfo dwarf = {0};
  bool success = false;

  if (!read_file(path, &contents, &size, diagnostics))
    goto done;
  if (!wasm_dwarf_prepare_input(contents, size, &filtered, &filtered_size, &dwarf, diagnostics))
    goto done;
  source = BinaryenModuleReadWithFeatures(filtered, filtered_size, binaryen_decode_features());
  if (source == NULL || !BinaryenModuleValidate(source)) {
    diagnostics_error(diagnostics, "Binaryen could not load '%s' as a valid Wasm module", path);
    goto done;
  }
  if (!bind_dwarf_function_names(source, &dwarf, diagnostics))
    goto done;
  text = BinaryenModuleAllocateAndWriteText(source);
  if (text == NULL) {
    diagnostics_error(diagnostics,
                      "Binaryen could not print '%s' as Wasm text (for example, a debug/name string may not be "
                      "valid UTF-8); this affects --report-profile only, not normal translation",
                      path);
    goto done;
  }
  for (index = 0; index < BinaryenGetNumFunctions(source); ++index) {
    BinaryenFunctionRef function = BinaryenGetFunctionByIndex(source, index);
    const char *import_module = BinaryenFunctionImportGetModule(function);
    if (import_module != NULL && import_module[0] != '\0')
      ++import_count;
  }

  fprintf(stream, "VirconWasm profile report\n");
  fprintf(stream, "input: %s\n", path);
  fprintf(stream, "Binaryen features: 0x%08X\n", (unsigned)BinaryenModuleGetFeatures(source));
  fprintf(stream, "functions: %u (%u imports, %u defined)\n", (unsigned)BinaryenGetNumFunctions(source),
          (unsigned)import_count, (unsigned)(BinaryenGetNumFunctions(source) - import_count));
  fprintf(stream, "exports: %u\n", (unsigned)BinaryenGetNumExports(source));
  fprintf(stream, "globals: %u\n", (unsigned)BinaryenGetNumGlobals(source));
  fprintf(stream, "tables: %u\n", (unsigned)BinaryenGetNumTables(source));
  fprintf(stream, "element segments: %u\n", (unsigned)BinaryenGetNumElementSegments(source));
  fprintf(stream, "data segments: %u\n", (unsigned)BinaryenGetNumDataSegments(source));
  fprintf(stream, "memory: %s\n", BinaryenHasMemory(source) ? "present" : "absent");
  if (!dwarf.present)
    fputs("DWARF: absent\n", stream);
  else {
    fprintf(stream, "DWARF: %zu custom section%s filtered before Binaryen\n", dwarf.section_count,
            dwarf.section_count == 1 ? "" : "s");
    fprintf(stream, "DWARF line table: %s", dwarf.line_table_supported ? "supported" : "unavailable");
    if (dwarf.line_version != 0)
      fprintf(stream, " (version %u)", dwarf.line_version);
    if (dwarf.line_error != NULL)
      fprintf(stream, ": %s", dwarf.line_error);
    fputc('\n', stream);
    fputs("DWARF sections:", stream);
    for (size_t section = 0; section < dwarf.section_count; ++section)
      fprintf(stream, " %s", dwarf.section_names[section]);
    fputc('\n', stream);
  }
  fputs("\nFunctions:\n", stream);
  for (index = 0; index < BinaryenGetNumFunctions(source); ++index) {
    BinaryenFunctionRef function = BinaryenGetFunctionByIndex(source, index);
    const char *name = BinaryenFunctionGetName(function);
    const char *import_module = BinaryenFunctionImportGetModule(function);
    const char *import_name = BinaryenFunctionImportGetBase(function);
    const WasmDwarfFunctionLocation *location = NULL;
    fprintf(stream, "  [%u] %s", (unsigned)index, name != NULL && name[0] != '\0' ? name : "<unnamed>");
    if (import_module != NULL && import_module[0] != '\0')
      fprintf(stream, " import %s.%s", import_module, import_name != NULL ? import_name : "<unnamed>");
    else {
      location = wasm_dwarf_find_function(&dwarf, name, defined_index++);
      fprintf(stream, " defined locals=%u", (unsigned)BinaryenFunctionGetNumVars(function));
    }
    fputs(" params=", stream);
    print_binaryen_type_tuple(stream, BinaryenFunctionGetParams(function));
    fputs(" results=", stream);
    print_binaryen_type_tuple(stream, BinaryenFunctionGetResults(function));
    if (location != NULL && location->file != NULL)
      fprintf(stream, " source=%s:%u:%u", location->file, location->line, location->column);
    fputc('\n', stream);
  }
  if (dwarf.row_count != 0) {
    fputs("\nDWARF line rows (original code-section payload offsets):\n", stream);
    for (size_t i = 0; i < dwarf.row_count; ++i) {
      const WasmDwarfLineRow *row = &dwarf.rows[i];
      if (row->end_sequence)
        fprintf(stream, "  0x%08" PRIx32 " end_sequence\n", row->address);
      else
        fprintf(stream, "  0x%08" PRIx32 " %s:%" PRIu32 ":%" PRIu32 "\n",
                row->address, row->file, row->line, row->column);
    }
  }
  fputs("\nBinaryen Wasm text (complete module; inspect this for every "
        "expression):\n",
        stream);
  fputs(text, stream);
  if (text[0] != '\0' && text[strlen(text) - 1] != '\n')
    fputc('\n', stream);
  success = ferror(stream) == 0;
  if (!success)
    diagnostics_error(diagnostics, "cannot write Wasm profile report");
done:
  free(text);
  free(filtered);
  free(contents);
  wasm_dwarf_dispose(&dwarf);
  if (source != NULL)
    BinaryenModuleDispose(source);
  return success;
}

/* Reads single-memory metadata through Binaryen's C API. The current Binaryen
 * C API models the core memory as name "0"; VirconWasm validates it as the
 * one default memory. Do not print the module as WAT here: arbitrary Wasm name
 * custom-section bytes need not be UTF-8, while translation never needs them.
 */
static bool read_memory_metadata(BinaryenModuleRef source, uint32_t memory_count, WasmModule *module,
                                 Diagnostics *diagnostics) {
  const char *memory_name = "0";
  BinaryenIndex initial, maximum;
  const char *import_module;

  if (!BinaryenHasMemory(source)) {
    module->has_memory = false;
    module->memory_count = memory_count;
    return true;
  }

  /* Imported memory lives in section 2 rather than section 5. It is still a
   * single memory for the purposes of the normal validator, which will reject
   * it through has_imported_memory below. */
  if (memory_count == 0)
    memory_count = 1;
  initial = BinaryenMemoryGetInitial(source, memory_name);
  if (initial > UINT32_MAX) {
    diagnostics_error(diagnostics, "Wasm memory initial size exceeds VirconWasm's 32-bit page limit");
    return false;
  }
  module->has_memory = true;
  module->memory_count = memory_count;
  module->memory_initial_pages = (uint32_t)initial;
  module->memory_has_max = BinaryenMemoryHasMax(source, memory_name);
  if (module->memory_has_max) {
    maximum = BinaryenMemoryGetMax(source, memory_name);
    if (maximum > UINT32_MAX) {
      diagnostics_error(diagnostics, "Wasm memory maximum exceeds VirconWasm's 32-bit page limit");
      return false;
    }
    module->memory_max_pages = (uint32_t)maximum;
  }
  import_module = BinaryenMemoryImportGetModule(source, memory_name);
  module->has_imported_memory = import_module != NULL && import_module[0] != '\0';
  module->memory_is_shared = BinaryenMemoryIsShared(source, memory_name);
  module->memory_is_64 = BinaryenMemoryIs64(source, memory_name);
  return true;
}

/* Records the first reason a table cannot use the immutable static-table
 * profile. Validation reports it after the complete compiler-owned module has
 * been decoded, keeping Binaryen details out of later stages. */
static bool record_table_initialization_error(WasmModule *module, const char *message) {
  if (!module->table_initialization_supported)
    return true;
  module->table_initialization_supported = false;
  module->table_initialization_error = copy_string(message);
  return module->table_initialization_error != NULL;
}

/* Finds one decoded table by its internal Wasm name. */
static WasmTable *find_mutable_table(WasmModule *module, const char *name) {
  size_t index;
  for (index = 0; index < module->table_count; ++index)
    if (name != NULL && strcmp(module->tables[index].name, name) == 0)
      return &module->tables[index];
  return NULL;
}

/* Decodes immutable table declarations and applies active constant-offset
 * element segments in instantiation order. Later overlapping segments replace
 * earlier slots exactly as Wasm initialization does. */
static bool read_tables(BinaryenModuleRef source, WasmModule *module, Diagnostics *diagnostics) {
  BinaryenIndex index;
  module->table_initialization_supported = true;
  module->table_count = BinaryenGetNumTables(source);
  module->element_segment_count = BinaryenGetNumElementSegments(source);
  if (module->table_count == 0)
    return module->element_segment_count == 0 ||
           record_table_initialization_error(module, "element segments exist without a declared table");
  module->tables = calloc(module->table_count, sizeof(*module->tables));
  if (module->tables == NULL) {
    diagnostics_error(diagnostics, "out of memory decoding Wasm tables");
    return false;
  }
  for (index = 0; index < module->table_count; ++index) {
    BinaryenTableRef source_table = BinaryenGetTableByIndex(source, index);
    WasmTable *table = &module->tables[index];
    const char *import_module = BinaryenTableImportGetModule(source_table);
    BinaryenIndex initial = BinaryenTableGetInitial(source_table);
    BinaryenIndex maximum = BinaryenTableGetMax(source_table);
    if (initial > UINT32_MAX || maximum > UINT32_MAX) {
      diagnostics_error(diagnostics, "Wasm table size exceeds VirconWasm's 32-bit limit");
      return false;
    }
    table->name = copy_string(BinaryenTableGetName(source_table));
    table->initial = (uint32_t)initial;
    table->has_max = BinaryenTableHasMax(source_table);
    table->maximum = table->has_max ? (uint32_t)maximum : 0;
    table->is_imported = import_module != NULL && import_module[0] != '\0';
    table->is_funcref = BinaryenTableGetType(source_table) == BinaryenTypeFuncref();
    table->slots = calloc(table->initial == 0 ? 1 : table->initial, sizeof(*table->slots));
    if (table->name == NULL || table->slots == NULL) {
      diagnostics_error(diagnostics, "out of memory decoding Wasm table contents");
      return false;
    }
  }
  for (index = 0; index < module->element_segment_count; ++index) {
    BinaryenElementSegmentRef segment = BinaryenGetElementSegmentByIndex(source, index);
    BinaryenExpressionRef offset_expression;
    WasmTable *table;
    int32_t signed_offset;
    uint64_t end;
    BinaryenIndex item;
    if (BinaryenElementSegmentIsPassive(segment)) {
      if (!record_table_initialization_error(module, "passive element segments are unsupported"))
        return false;
      continue;
    }
    table = find_mutable_table(module, BinaryenElementSegmentGetTable(segment));
    offset_expression = BinaryenElementSegmentGetOffset(segment);
    if (table == NULL || offset_expression == NULL || BinaryenExpressionGetId(offset_expression) != BinaryenConstId() ||
        BinaryenExpressionGetType(offset_expression) != BinaryenTypeInt32()) {
      if (!record_table_initialization_error(
              module, "active element segments require one known table and a constant i32 offset"))
        return false;
      continue;
    }
    signed_offset = BinaryenConstGetValueI32(offset_expression);
    end = signed_offset < 0 ? UINT64_MAX
                            : (uint64_t)(uint32_t)signed_offset + BinaryenElementSegmentGetLength(segment);
    if (end > table->initial) {
      if (!record_table_initialization_error(module, "active element segment lies outside the initial table"))
        return false;
      continue;
    }
    for (item = 0; item < BinaryenElementSegmentGetLength(segment); ++item) {
      size_t slot = (size_t)(uint32_t)signed_offset + item;
      const char *function_name = BinaryenElementSegmentGetData(segment, item);
      free(table->slots[slot]);
      table->slots[slot] = function_name == NULL || function_name[0] == '\0' ? NULL : copy_string(function_name);
      if (function_name != NULL && function_name[0] != '\0' && table->slots[slot] == NULL) {
        diagnostics_error(diagnostics, "out of memory decoding Wasm element segment");
        return false;
      }
    }
  }
  return true;
}

/* Prefer the selected entry export when several public names refer to it. */
static const char *exported_function_name(const WasmModule *module, const char *internal_name,
                                           const char *preferred) {
  const char *name = NULL;
  for (size_t i = 0; i < module->export_count; ++i) {
    const WasmExport *export_ref = &module->exports[i];
    if (!export_ref->is_function || strcmp(export_ref->value, internal_name) != 0)
      continue;
    if (preferred == NULL || strcmp(export_ref->name, preferred) == 0)
      return export_ref->name;
    if (name == NULL)
      name = export_ref->name;
  }
  return name;
}

/* V32DBG uses assembler identifiers, and v32sim also accepts case-insensitive
 * lookups. Keep the generated-name prefix reserved for index fallbacks. */
static bool usable_debug_name(const char *name) {
  /* The complete label fits the lowerer's 64-byte buffer with its NUL. */
  const size_t max_name = 64 - sizeof("__function_");
  const size_t prefix_size = sizeof("wasm_function_") - 1;
  char prefix[sizeof("wasm_function_")] = {0};
  size_t length = 0;
  if (name == NULL || name[0] == '\0' || (name[0] >= '0' && name[0] <= '9'))
    return false;
  for (; name[length] != '\0'; ++length) {
    unsigned char c = (unsigned char)name[length];
    if (length >= max_name || !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') || c == '_'))
      return false;
    if (length < prefix_size)
      prefix[length] = (char)tolower(c);
  }
  return strcmp(prefix, "wasm_function_") != 0 &&
         strncmp(prefix, "__wasm_", sizeof("__wasm_") - 1) != 0 &&
         strncmp(prefix, "__function_", sizeof("__function_") - 1) != 0;
}

static bool set_debug_local(WasmFunction *function, size_t index, const char *name, bool is_unsigned) {
  if (function->debug_locals == NULL) {
    size_t count = function->param_count + function->local_count;
    function->debug_locals = calloc(count, sizeof(*function->debug_locals));
    if (function->debug_locals == NULL)
      return false;
  }
  char *copy = copy_string(name);
  if (copy == NULL)
    return false;
  free(function->debug_locals[index].name);
  function->debug_locals[index] = (WasmDebugLocal){.name = copy, .is_unsigned = is_unsigned};
  return true;
}

/* Preserve only names that can be emitted unquoted in a V32DBG record. */
static bool read_debug_local_names(BinaryenFunctionRef source, WasmFunction *function) {
  size_t count = function->param_count + function->local_count;
  for (size_t i = 0; i < count; ++i) {
    if (!BinaryenFunctionHasLocalName(source, (BinaryenIndex)i))
      continue;
    const char *name = BinaryenFunctionGetLocalName(source, (BinaryenIndex)i);
    if (usable_debug_name(name) && !set_debug_local(function, i, name, false))
      return false;
  }
  return true;
}

typedef struct DwarfVariableContext {
  const WasmDwarfInfo *dwarf;
  WasmModule *module;
  bool ranged_debug;
  bool fixed_stack_pointer;
} DwarfVariableContext;

static bool assigns_stack_pointer(const WasmExpr *expr) {
  if (expr == NULL)
    return false;
  if (expr->kind == WASM_EXPR_STACK_POINTER_SET)
    return true;
  for (size_t i = 0; i < expr->child_count; ++i)
    if (assigns_stack_pointer(expr->children[i]))
      return true;
  return false;
}

static bool has_fixed_stack_pointer(const WasmModule *module) {
  if (!module->stack_pointer_global_is_valid)
    return false;
  for (size_t i = 0; i < module->function_count; ++i)
    if (assigns_stack_pointer(module->functions[i].body))
      return false;
  return true;
}

/* Restrict absolute frame locations to one straight-line invocation at a
 * time, with no control-flow path that bypasses the frame initialization. */
static bool is_fixed_frame_leaf(const WasmExpr *expr, uint32_t base, unsigned *writes) {
  switch (expr->kind) {
  case WASM_EXPR_CALL: case WASM_EXPR_CALL_INDIRECT: case WASM_EXPR_IF: case WASM_EXPR_LOOP:
  case WASM_EXPR_BR: case WASM_EXPR_BR_IF: case WASM_EXPR_BR_TABLE:
    return false;
  case WASM_EXPR_LOCAL_SET:
    if (expr->index == base && ++*writes > 1)
      return false;
    break;
  default: break;
  }
  for (size_t i = 0; i < expr->child_count; ++i)
    if (!is_fixed_frame_leaf(expr->children[i], base, writes))
      return false;
  return true;
}

static uint32_t first_debug_address(const WasmExpr *expr) {
  uint32_t address = expr->debug_wasm_address != 0 ? expr->debug_wasm_address : UINT32_MAX;
  for (size_t i = 0; i < expr->child_count; ++i) {
    uint32_t child = first_debug_address(expr->children[i]);
    if (child < address)
      address = child;
  }
  return address;
}

/* Prove the byte address and start after the first matching store, rather
 * than showing a prior invocation's memory during the prologue. */
static bool resolve_fixed_frame_location(const WasmModule *module, const WasmFunction *function,
                                         WasmValueType type, uint32_t local, int32_t offset,
                                         WasmCodeSpan *range, uint32_t *word) {
  const WasmExpr *body = function->body;
  unsigned writes = 0;
  if (body->kind != WASM_EXPR_BLOCK || body->child_count < 3 || offset < 0 ||
      !is_fixed_frame_leaf(body, local, &writes))
    return false;
  const WasmExpr *setup = body->children[0];
  if (setup->kind != WASM_EXPR_LOCAL_SET || setup->is_tee || setup->index != local || setup->child_count != 1)
    return false;
  const WasmExpr *origin = setup->children[0];
  uint32_t subtract = 0;
  if (origin->kind == WASM_EXPR_BINARY && origin->binary_op == WASM_BINARY_SUB &&
      origin->child_count == 2 && origin->children[1]->kind == WASM_EXPR_I32_CONST) {
    subtract = (uint32_t)origin->children[1]->i32_value;
    origin = origin->children[0];
  }
  if (origin->kind != WASM_EXPR_STACK_POINTER_GET || subtract > module->stack_pointer_initial)
    return false;
  uint32_t width = type == WASM_VALUE_I64 ? 8u : 4u;
  uint64_t address = (uint64_t)(module->stack_pointer_initial - subtract) + (uint32_t)offset;
  if (address % VIRCON_WORD_BYTES != 0 || address + width > VIRCON_LINEAR_MEMORY_BYTES ||
      address + width > (uint64_t)module->memory_initial_pages * VIRCON_WASM_PAGE_BYTES)
    return false;

  for (size_t i = 1; i + 1 < body->child_count; ++i) {
    const WasmExpr *store = body->children[i];
    if (store->kind != WASM_EXPR_STORE || store->value_type != type || store->bytes != width ||
        store->offset != (uint32_t)offset || store->child_count != 2 || store->debug_wasm_address == 0 ||
        store->children[0]->kind != WASM_EXPR_LOCAL_GET || store->children[0]->index != local)
      continue;
    uint32_t initialized = first_debug_address(body->children[i + 1]);
    if (initialized <= store->debug_wasm_address || initialized >= range->end)
      return false;
    if (range->start < initialized)
      range->start = initialized;
    *word = VIRCON_LINEAR_MEMORY_BASE + (uint32_t)(address / VIRCON_WORD_BYTES);
    return true;
  }
  return false;
}

static bool has_debug_address(const WasmExpr *expr, WasmCodeSpan range) {
  if (expr->debug_wasm_address >= range.start && expr->debug_wasm_address < range.end)
    return true;
  for (size_t i = 0; i < expr->child_count; ++i)
    if (has_debug_address(expr->children[i], range))
      return true;
  return false;
}

static bool retain_debug_scope(WasmFunction *function, const WasmDwarfVariable *source, size_t *scope) {
  *scope = 0;
  for (size_t depth = 0; depth < source->scope_count; ++depth) {
    const WasmDwarfScope *block = &source->scopes[depth];
    size_t index = 0;
    while (index < function->debug_scope_count && function->debug_scopes[index].die_offset != block->die_offset)
      ++index;
    if (index == function->debug_scope_count) {
      if (index == SIZE_MAX / sizeof(*function->debug_scopes))
        return false;
      WasmDebugScope *scopes = realloc(function->debug_scopes, (index + 1) * sizeof(*scopes));
      if (scopes == NULL)
        return false;
      function->debug_scopes = scopes;
      WasmCodeSpan *ranges = malloc(block->range_count * sizeof(*ranges));
      if (ranges == NULL)
        return false;
      memcpy(ranges, block->ranges, block->range_count * sizeof(*ranges));
      scopes[index] = (WasmDebugScope){block->die_offset, *scope, depth + 1, ranges, block->range_count};
      ++function->debug_scope_count;
    }
    *scope = index + 1;
  }
  return true;
}

/* Location-list entries arrive together, in address order, for each DIE. */
static bool append_debug_range(WasmFunction *function, const WasmDwarfVariable *source,
                               WasmValueType type, WasmCodeSpan range, uint32_t location, bool linear_memory) {
  size_t count = function->debug_variable_count;
  WasmDebugVariable *variable = count == 0 ? NULL : &function->debug_variables[count - 1];
  if (variable == NULL || variable->die_offset != source->die_offset) {
    if (count == SIZE_MAX / sizeof(*variable))
      return false;
    size_t scope;
    if (!retain_debug_scope(function, source, &scope))
      return false;
    WasmDebugVariable *variables = realloc(function->debug_variables, (count + 1) * sizeof(*variables));
    if (variables == NULL)
      return false;
    function->debug_variables = variables;
    variable = &variables[count];
    *variable = (WasmDebugVariable){
        .die_offset = source->die_offset,
        .scope = scope,
        .visible_from = linear_memory ? range.start : source->visible_from,
        .name = copy_string(source->name),
        .type = type,
        .is_unsigned = source->kind == WASM_DWARF_UNSIGNED,
        .linear_memory = linear_memory,
    };
    ++function->debug_variable_count;
    if (variable->name == NULL)
      return false;
  }
  if (variable->range_count == SIZE_MAX / sizeof(*variable->ranges))
    return false;
  WasmDebugRange *ranges = realloc(variable->ranges, (variable->range_count + 1) * sizeof(*ranges));
  if (ranges == NULL)
    return false;
  variable->ranges = ranges;
  ranges[variable->range_count++] = (WasmDebugRange){range.start, range.end, location};
  return true;
}

/* Require an exact original body and a matching type for every native home. */
static bool bind_dwarf_variable(void *opaque, const WasmDwarfVariable *source, WasmCodeSpan range,
                                uint32_t local, const int32_t *frame_offset) {
  DwarfVariableContext *context = opaque;
  WasmCodeSpan body = source->body;
  bool fixed_parameter = frame_offset == NULL && source->is_parameter &&
                         range.start == body.start && range.end == body.end;
  if (!usable_debug_name(source->name) || (!fixed_parameter && !context->ranged_debug))
    return true;
  for (size_t i = 0; i < context->dwarf->function_count; ++i) {
    const WasmDwarfFunctionLocation *location = &context->dwarf->functions[i];
    if (location->body.start != body.start || location->body.end != body.end)
      continue;
    if (location->function_name == NULL)
      return true;
    const WasmFunction *function = wasm_module_find_function(context->module, location->function_name);
    if (function == NULL || function->is_import || local >= function->param_count + function->local_count)
      return true;
    bool incoming = local < function->param_count;
    WasmValueType type = incoming ? function->params[local] : function->locals[local - function->param_count];
    WasmValueType expected = source->kind == WASM_DWARF_I64 ? WASM_VALUE_I64 :
                             source->kind == WASM_DWARF_FLOAT ? WASM_VALUE_F32 : WASM_VALUE_I32;
    WasmFunction *out = &context->module->functions[function->index];
    if (frame_offset != NULL) {
      uint32_t word;
      if (context->fixed_stack_pointer && type == WASM_VALUE_I32 &&
          resolve_fixed_frame_location(context->module, function, expected, local, *frame_offset, &range, &word))
        return append_debug_range(out, source, expected, range, word, true);
      return true;
    }
    if (type != expected)
      return true;
    if (fixed_parameter && incoming)
      return set_debug_local(out, local, source->name, source->kind == WASM_DWARF_UNSIGNED);
    if (context->ranged_debug && has_debug_address(function->body, range))
      return append_debug_range(out, source, type, range, local, false);
    return true;
  }
  return true;
}

/* A loop fast path can keep an updated parameter in a register until exit. */
static void discard_mutable_parameter_names(WasmFunction *function, const WasmExpr *expr) {
  if (expr->kind == WASM_EXPR_LOCAL_SET && expr->index < function->param_count) {
    free(function->debug_locals[expr->index].name);
    function->debug_locals[expr->index].name = NULL;
  }
  for (size_t i = 0; i < expr->child_count; ++i)
    discard_mutable_parameter_names(function, expr->children[i]);
}

static int compare_debug_names(const void *left, const void *right) {
  const WasmFunction *a = *(WasmFunction *const *)left;
  const WasmFunction *b = *(WasmFunction *const *)right;
  const unsigned char *x = (const unsigned char *)a->debug_name;
  const unsigned char *y = (const unsigned char *)b->debug_name;
  while (*x != '\0' && tolower(*x) == tolower(*y)) {
    ++x;
    ++y;
  }
  return tolower(*x) - tolower(*y);
}

static bool disambiguate_debug_names(WasmModule *module, Diagnostics *diagnostics) {
  WasmFunction **named = calloc(module->function_count, sizeof(*named));
  if (module->function_count != 0 && named == NULL) {
    diagnostics_error(diagnostics, "out of memory resolving debug function names");
    return false;
  }
  size_t count = 0;
  for (size_t i = 0; i < module->function_count; ++i)
    if (module->functions[i].debug_name != NULL)
      named[count++] = &module->functions[i];
  if (count > 1)
    qsort(named, count, sizeof(*named), compare_debug_names);
  for (size_t i = 0; i < count;) {
    size_t end = i + 1;
    while (end < count && compare_debug_names(&named[i], &named[end]) == 0)
      ++end;
    if (end > i + 1)
      for (size_t j = i; j < end; ++j)
        named[j]->debug_name = NULL;
    i = end;
  }
  free(named);
  return true;
}

/* Copies scalar global declarations before decoding expressions that use them. */
static bool read_globals(BinaryenModuleRef source, WasmModule *module, Diagnostics *diagnostics) {
  size_t index;
  module->global_count = BinaryenGetNumGlobals(source);
  module->globals = calloc(module->global_count, sizeof(*module->globals));
  if (module->global_count != 0 && module->globals == NULL) {
    diagnostics_error(diagnostics, "out of memory recording Wasm globals");
    return false;
  }
  for (index = 0; index < module->global_count; ++index) {
    BinaryenGlobalRef source_global = BinaryenGetGlobalByIndex(source, index);
    BinaryenExpressionRef initializer = BinaryenGlobalGetInitExpr(source_global);
    const char *name = BinaryenGlobalGetName(source_global);
    const char *import_module = BinaryenGlobalImportGetModule(source_global);
    WasmGlobal *global = &module->globals[index];
    global->name = copy_string(name != NULL ? name : "");
    global->import_module = copy_string(import_module != NULL ? import_module : "");
    if (global->name == NULL || global->import_module == NULL) {
      diagnostics_error(diagnostics, "out of memory recording Wasm global %zu", index);
      return false;
    }
    global->type = convert_type(BinaryenGlobalGetType(source_global));
    global->is_mutable = BinaryenGlobalIsMutable(source_global);
    global->is_stack_pointer = strcmp(global->name, "__stack_pointer") == 0;
    if (initializer != NULL && BinaryenExpressionGetId(initializer) == BinaryenConstId() &&
        BinaryenExpressionGetType(initializer) == BinaryenGlobalGetType(source_global)) {
      if (global->type == WASM_VALUE_I32) {
        global->initializer_bits = (uint32_t)BinaryenConstGetValueI32(initializer);
        global->initializer_is_const = true;
      } else if (global->type == WASM_VALUE_F32) {
        float initial = BinaryenConstGetValueF32(initializer);
        memcpy(&global->initializer_bits, &initial, sizeof(initial));
        global->initializer_is_const = true;
      }
    }
    if (global->is_stack_pointer) {
      module->has_stack_pointer_global = true;
      if (global->is_mutable && global->type == WASM_VALUE_I32 && global->import_module[0] == '\0' &&
          global->initializer_is_const) {
        module->stack_pointer_name = copy_string(global->name);
        if (module->stack_pointer_name == NULL) {
          diagnostics_error(diagnostics, "out of memory recording Wasm stack-pointer global");
          return false;
        }
        module->stack_pointer_initial = global->initializer_bits;
        module->stack_pointer_global_is_valid = true;
      }
    }
  }
  return true;
}

/* Copies Binaryen data segments into the compiler-owned module representation.
 */
static bool read_data_segments(BinaryenModuleRef source, WasmModule *module, bool offsets_are_i32_const,
                               Diagnostics *diagnostics) {
  BinaryenIndex index;
  module->data_segment_count = BinaryenGetNumDataSegments(source);
  module->data_segments = calloc(module->data_segment_count, sizeof(*module->data_segments));
  if (module->data_segment_count != 0 && module->data_segments == NULL) {
    diagnostics_error(diagnostics, "out of memory reading Wasm data segments");
    return false;
  }
  for (index = 0; index < module->data_segment_count; ++index) {
    BinaryenDataSegmentRef segment = BinaryenGetDataSegmentByIndex(source, index);
    WasmDataSegment *out = &module->data_segments[index];
    out->offset = BinaryenGetDataSegmentByteOffset(source, segment);
    out->size = BinaryenGetDataSegmentByteLength(segment);
    out->is_passive = BinaryenGetDataSegmentPassive(segment);
    /* Binaryen exposes an active segment's evaluated byte offset, while the
     * narrow metadata scan preserves the profile's stricter source-form rule:
     * every active segment must originate from i32.const. */
    out->offset_is_i32_const = !out->is_passive && offsets_are_i32_const;
    out->bytes = malloc(out->size == 0 ? 1 : out->size);
    if (out->bytes == NULL) {
      diagnostics_error(diagnostics, "out of memory copying Wasm data segment");
      return false;
    }
    BinaryenCopyDataSegmentData(segment, (char *)out->bytes);
  }
  return true;
}

/* Returns whether a module has linker scaffolding targeted by the cleanup
 * profile. Hand-authored Wasm without it retains the existing direct-input
 * validation behavior; linked frontend modules normally carry a table, global,
 * or element segment that triggers the profile. */
static bool has_non_entry_function_export(BinaryenModuleRef source, const char *entry_name) {
  BinaryenIndex index;
  for (index = 0; index < BinaryenGetNumExports(source); ++index) {
    BinaryenExportRef export_ref = BinaryenGetExportByIndex(source, index);
    if (BinaryenExportGetKind(export_ref) == BinaryenExternalFunction() &&
        strcmp(BinaryenExportGetName(export_ref), entry_name) != 0)
      return true;
  }
  return false;
}

/* Returns whether a module has linker scaffolding targeted by the cleanup
 * profile. Extra frontend/runtime function exports are inert to a cartridge:
 * wasm2vircon exposes exactly its configured entry and removes them before
 * Binaryen computes the direct-call reachability closure. */
static bool needs_binaryen_normalization(BinaryenModuleRef source, const char *entry_name) {
  return BinaryenGetNumGlobals(source) != 0 || BinaryenGetNumTables(source) != 0 ||
         BinaryenGetNumElementSegments(source) != 0 || has_non_entry_function_export(source, entry_name);
}

/* Keeps the selected cartridge entry while removing inert frontend exports.
 *
 * TinyGo's wasm-unknown runtime, for example, exports f32 and f64 min/max
 * helpers even when the program does not call them. Keeping those exports
 * prevents remove-unused-module-elements from discarding their unsupported
 * f64 implementation. This is intentionally export cleanup, not a claim that
 * VirconWasm supports arbitrary exported functions. */
static bool remove_non_entry_function_exports(BinaryenModuleRef source, const char *entry_name,
                                              Diagnostics *diagnostics) {
  BinaryenIndex index = BinaryenGetNumExports(source);
  while (index != 0) {
    BinaryenExportRef export_ref;
    const char *name;
    --index;
    export_ref = BinaryenGetExportByIndex(source, index);
    name = BinaryenExportGetName(export_ref);
    if (BinaryenExportGetKind(export_ref) == BinaryenExternalFunction() && strcmp(name, entry_name) != 0) {
      char *copy = copy_string(name);
      if (copy == NULL) {
        diagnostics_error(diagnostics, "out of memory removing non-entry Wasm export '%s'", name);
        return false;
      }
      BinaryenRemoveExport(source, copy);
      free(copy);
    }
  }
  return true;
}

/* Restores the input memory image after a cleanup pass removed part of it.
 *
 * Active data is meaningful to this frontend even when Binaryen determines
 * that the Wasm body does not read it: wasm2vircon uses it to initialize the
 * cartridge's writable linear-memory image. */
static bool restore_memory_image(BinaryenModuleRef source, const WasmModule *original, Diagnostics *diagnostics) {
  const char **data = NULL;
  BinaryenExpressionRef *offsets = NULL;
  BinaryenIndex *sizes = NULL;
  bool *passives = NULL;
  size_t index;

  if (original->data_segment_count != 0) {
    data = calloc(original->data_segment_count, sizeof(*data));
    offsets = calloc(original->data_segment_count, sizeof(*offsets));
    sizes = calloc(original->data_segment_count, sizeof(*sizes));
    passives = calloc(original->data_segment_count, sizeof(*passives));
    if (data == NULL || offsets == NULL || sizes == NULL || passives == NULL) {
      diagnostics_error(diagnostics, "out of memory restoring normalized Wasm data segments");
      free(data);
      free(offsets);
      free(sizes);
      free(passives);
      return false;
    }
    for (index = 0; index < original->data_segment_count; ++index) {
      const WasmDataSegment *segment = &original->data_segments[index];
      data[index] = (const char *)segment->bytes;
      offsets[index] = BinaryenConst(source, BinaryenLiteralInt32((int32_t)segment->offset));
      sizes[index] = (BinaryenIndex)segment->size;
      passives[index] = segment->is_passive;
    }
  }
  BinaryenSetMemory(source, original->memory_initial_pages,
                    original->memory_has_max ? original->memory_max_pages : UINT32_MAX, NULL, NULL, data, passives,
                    offsets, sizes, (BinaryenIndex)original->data_segment_count, original->memory_is_shared,
                    original->memory_is_64, "0");
  free(data);
  free(offsets);
  free(sizes);
  free(passives);
  return true;
}

/* Runs one explicit Binaryen normalization profile without creating a file.
 *
 * The compiler-owned decoder still receives a fresh Binaryen module from the
 * optimized bytes. This keeps Binaryen objects at the Wasm frontend boundary
 * rather than leaking them into validation or V32 lowering. */
static BinaryenModuleRef normalize_binaryen_module(BinaryenModuleRef source, const char *entry_name,
                                                   const WasmBinaryMetadata *input_metadata,
                                                   WasmBinaryMetadata *output_metadata,
                                                   WasmInputOptimization optimization, Diagnostics *diagnostics) {
  static const char *cleanup[] = {"remove-unused-module-elements", "vacuum"};
  static const char *locals[] = {"remove-unused-module-elements", "simplify-locals-nostructure", "vacuum"};
  static const char *loops[] = {"remove-unused-module-elements", "licm", "vacuum"};
  static const char *cse[] = {"remove-unused-module-elements", "local-cse", "optimize-instructions", "vacuum"};
  const char **passes = cleanup;
  size_t pass_count = sizeof(cleanup) / sizeof(*cleanup);
  switch (optimization) {
  case WASM_INPUT_LOCALS:
    passes = locals;
    pass_count = sizeof(locals) / sizeof(*locals);
    break;
  case WASM_INPUT_LOOPS:
    passes = loops;
    pass_count = sizeof(loops) / sizeof(*loops);
    break;
  case WASM_INPUT_CSE:
    passes = cse;
    pass_count = sizeof(cse) / sizeof(*cse);
    break;
  default:
    break;
  }
  BinaryenModuleAllocateAndWriteResult encoded;
  BinaryenModuleRef normalized;
  WasmModule original_image = {0};
  bool previous_debug_info;
  /* The cleanup pass may remove an unused memory. VirconWasm requires the
   * frontend-visible memory declaration even for a control-only module, so
   * retain its original empty declaration without retaining removed code/data.
   */
  if (!read_memory_metadata(source, input_metadata->memory_count, &original_image, diagnostics))
    return NULL;
  if (!read_data_segments(source, &original_image, input_metadata->active_data_offsets_are_i32_const, diagnostics)) {
    wasm_module_dispose(&original_image);
    return NULL;
  }

  /* Match the supported external profile's -g setting. Besides diagnostics,
   * this keeps the canonical __stack_pointer global name intact while passes
   * rebuild the module. The setting is process-global in Binaryen, so restore
   * the caller's state as soon as the normalized bytes are produced. */
  previous_debug_info = BinaryenGetDebugInfo();
  BinaryenSetDebugInfo(true);
  if (!remove_non_entry_function_exports(source, entry_name, diagnostics)) {
    BinaryenSetDebugInfo(previous_debug_info);
    wasm_module_dispose(&original_image);
    return NULL;
  }
  BinaryenModuleRunPasses(source, passes, pass_count);
  if (original_image.has_memory &&
      (!BinaryenHasMemory(source) || BinaryenGetNumDataSegments(source) != original_image.data_segment_count) &&
      !restore_memory_image(source, &original_image, diagnostics)) {
    BinaryenSetDebugInfo(previous_debug_info);
    wasm_module_dispose(&original_image);
    return NULL;
  }
  encoded = BinaryenModuleAllocateAndWrite(source, NULL);
  BinaryenSetDebugInfo(previous_debug_info);
  wasm_module_dispose(&original_image);
  if (encoded.binary == NULL || encoded.binaryBytes == 0) {
    diagnostics_error(diagnostics, "Binaryen could not serialize normalized Wasm");
    free(encoded.binary);
    free(encoded.sourceMap);
    return NULL;
  }
  if (!read_binary_module_metadata((const char *)encoded.binary, encoded.binaryBytes, output_metadata, diagnostics)) {
    free(encoded.binary);
    free(encoded.sourceMap);
    return NULL;
  }
  normalized = BinaryenModuleReadWithFeatures((char *)encoded.binary, encoded.binaryBytes,
                                               binaryen_decode_features());
  free(encoded.binary);
  free(encoded.sourceMap);
  if (normalized == NULL || !BinaryenModuleValidate(normalized)) {
    diagnostics_error(diagnostics, "Binaryen produced invalid normalized Wasm");
    if (normalized != NULL)
      BinaryenModuleDispose(normalized);
    return NULL;
  }
  return normalized;
}

/* Binaryen emits a one-line Wasm source map with base64 VLQ segments. */
static bool read_map_delta(const char **cursor, int64_t *delta) {
  static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  uint64_t value = 0;
  for (unsigned shift = 0; shift <= 35; shift += 5) {
    const char *digit = **cursor == '\0' ? NULL : strchr(digits, **cursor);
    if (digit == NULL)
      return false;
    unsigned bits = (unsigned)(digit - digits);
    ++*cursor;
    value |= (uint64_t)(bits & 31) << shift;
    if ((bits & 32) == 0) {
      *delta = (value & 1) != 0 ? -(int64_t)(value >> 1) : (int64_t)(value >> 1);
      return true;
    }
  }
  return false;
}

typedef struct WasmMapPosition {
  int64_t offset, file, line, column;
  bool has_source;
} WasmMapPosition;

static bool read_map_segment(const char **cursor, WasmMapPosition *position) {
  int64_t delta;
  if (!read_map_delta(cursor, &delta) || delta < 0 || delta > UINT32_MAX - position->offset)
    return false;
  position->offset += delta;
  position->has_source = **cursor != ',' && **cursor != '"';
  if (position->has_source) {
    if (!read_map_delta(cursor, &delta))
      return false;
    position->file += delta;
    if (!read_map_delta(cursor, &delta))
      return false;
    position->line += delta;
    if (!read_map_delta(cursor, &delta))
      return false;
    position->column += delta;
    if (position->file < 0 || position->file > UINT32_MAX ||
        position->line < 0 || position->line > UINT32_MAX ||
        position->column < 0 || position->column > UINT32_MAX)
      return false;
  }
  if (**cursor == ',') {
    ++*cursor;
    return **cursor != '"';
  }
  return **cursor == '"';
}

static int compare_dwarf_addresses(const void *left, const void *right) {
  const WasmDwarfLineRow *a = left, *b = right;
  return (a->address > b->address) - (a->address < b->address);
}

/* A statement can start at an expression that emits no Vircon32 code.
 * Carry its anchor through contiguous rows for the same file and line. */
static void index_statement_rows(WasmDwarfInfo *dwarf) {
  qsort(dwarf->rows, dwarf->row_count, sizeof(*dwarf->rows), compare_dwarf_addresses);
  const WasmDwarfLineRow *statement = NULL;
  for (size_t i = 0; i < dwarf->row_count; ++i) {
    WasmDwarfLineRow *row = &dwarf->rows[i];
    if (row->end_sequence || row->line == 0 ||
        (i > 0 && dwarf->rows[i - 1].address == row->address) ||
        (i + 1 < dwarf->row_count && dwarf->rows[i + 1].address == row->address))
      statement = NULL;
    else if (row->is_statement)
      statement = row;
    else if (statement != NULL &&
             (row->sequence != statement->sequence || row->line != statement->line ||
              strcmp(row->file, statement->file) != 0))
      statement = NULL;
    row->statement = statement;
  }
}

static const WasmDwarfLineRow *statement_at(const WasmDwarfInfo *dwarf, uint32_t address, uint32_t body_start) {
  size_t lo = 0, hi = dwarf->row_count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (dwarf->rows[mid].address <= address)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo == 0)
    return NULL;
  const WasmDwarfLineRow *row = &dwarf->rows[lo - 1];
  if (row->address != address && (lo == dwarf->row_count || dwarf->rows[lo].sequence != row->sequence))
    return NULL;
  const WasmDwarfLineRow *statement = row->statement;
  return statement != NULL && statement->address >= body_start ? statement : NULL;
}

/* Ask Binaryen where it writes each tagged expression. Verify that the
 * encoded body still represents the original instruction sequence before
 * translating any offsets. Rewritten bodies keep their function anchors. */
static bool map_expression_locations(BinaryenModuleRef source, const unsigned char *original,
                                     WasmDwarfInfo *dwarf, const ExpressionTags *tags,
                                     Diagnostics *diagnostics) {
  if (tags->count == 0)
    return true;
  bool debug_info = BinaryenGetDebugInfo();
  BinaryenSetDebugInfo(true);
  BinaryenModuleAllocateAndWriteResult written = BinaryenModuleAllocateAndWrite(source, "wasm2vircon.map");
  BinaryenSetDebugInfo(debug_info);

  size_t code_offset = 0, span_count = 0, span_index = 0;
  WasmCodeSpan *spans = NULL;
  const unsigned char *encoded = written.binary;
  const char *key = "\"mappings\":";
  const char *cursor = written.sourceMap == NULL ? NULL : strstr(written.sourceMap, key);
  bool success = true;
  if (cursor == NULL || encoded == NULL)
    goto done;
  cursor += strlen(key);
  while (isspace((unsigned char)*cursor))
    ++cursor;
  if (*cursor++ != '"')
    goto done;
  if (!wasm_read_code_spans(encoded, written.binaryBytes, &code_offset, &spans, &span_count, diagnostics)) {
    success = false;
    goto done;
  }

  index_statement_rows(dwarf);
  WasmMapPosition next = {0};
  if (!read_map_segment(&cursor, &next))
    goto done;
  int64_t previous_offset = -1;
  size_t previous_span = SIZE_MAX;
  uint32_t previous_original = UINT32_MAX;
  bool matching_body = false;
  WasmOffsetMatch body_offsets;
  bool more = true;
  while (more) {
    WasmMapPosition current = next;
    more = *cursor != '"';
    if (more && !read_map_segment(&cursor, &next))
      break;
    bool unique = current.offset != previous_offset && (!more || current.offset != next.offset);
    previous_offset = current.offset;
    if (!unique || !current.has_source || current.file != tags->file || current.column != 0 ||
        (uint64_t)current.line >= tags->count || (uint64_t)current.offset < code_offset)
      continue;

    size_t offset = (size_t)current.offset - code_offset;
    while (span_index < span_count && offset >= spans[span_index].end)
      ++span_index;
    if (span_index == span_count || offset < spans[span_index].start)
      continue;
    const ExpressionTag *tag = &tags->items[current.line];
    WasmCodeSpan original_body = tag->original_body;
    WasmCodeSpan span = spans[span_index];
    if (previous_span != span_index || previous_original != original_body.start) {
      previous_span = span_index;
      previous_original = original_body.start;
      matching_body = wasm_match_code_offsets(&body_offsets,
          original + dwarf->code_offset + original_body.start, original_body.end - original_body.start,
          encoded + code_offset + span.start, span.end - span.start);
    }
    size_t original_offset;
    if (!matching_body || !wasm_original_code_offset(&body_offsets, offset - span.start, &original_offset))
      continue;
    uint32_t address = original_body.start + (uint32_t)original_offset;
    const WasmDwarfLineRow *row = statement_at(dwarf, address, original_body.start);
    WasmExpr *expression = tag->expression;
    expression->debug_wasm_address = address;
    if (row == NULL || expression->debug_file != NULL)
      continue;
    expression->debug_file = copy_string(row->file);
    if (expression->debug_file == NULL) {
      diagnostics_error(diagnostics, "out of memory retaining a Wasm source location");
      success = false;
      goto done;
    }
    expression->debug_line = row->line;
    expression->debug_column = row->column;
  }
done:
  free(spans);
  free(written.binary);
  free(written.sourceMap);
  return success;
}

/* Loads, validates, and converts one Wasm module through the Binaryen C API. */
bool wasm_module_load(const char *path, const char *entry_name, WasmInputOptimization optimization, bool emit_debug,
                      bool ranged_debug, WasmModule *module, Diagnostics *diagnostics) {
  char *contents = NULL, *filtered = NULL;
  size_t size = 0, filtered_size = 0;
  BinaryenModuleRef source = NULL;
  BinaryenIndex index;
  WasmBinaryMetadata metadata;
  WasmDwarfInfo dwarf = {0};
  ExpressionTags tags = {0};
  size_t defined_index = 0;
  bool normalized_input = false;
  memset(module, 0, sizeof(*module));
  if (!read_file(path, &contents, &size, diagnostics))
    return false;
  if (!wasm_dwarf_prepare_input(contents, size, &filtered, &filtered_size, &dwarf, diagnostics)) {
    free(contents);
    return false;
  }
  source = BinaryenModuleReadWithFeatures(filtered, filtered_size, binaryen_decode_features());
  if (source != NULL && !read_binary_module_metadata(filtered, filtered_size, &metadata, diagnostics)) {
    free(filtered);
    free(contents);
    wasm_dwarf_dispose(&dwarf);
    BinaryenModuleDispose(source);
    return false;
  }
  free(filtered);
  if (!emit_debug || dwarf.row_count == 0) {
    free(contents);
    contents = NULL;
  }
  if (source == NULL || !BinaryenModuleValidate(source)) {
    diagnostics_error(diagnostics,
                      "Binaryen could not load '%s' as valid Wasm before VirconWasm validation; bulk memory "
                      "(memory.copy and memory.fill) is enabled, so this indicates malformed input, a newer "
                      "unsupported proposal, or an incompatible Binaryen version",
                      path);
    if (source)
      BinaryenModuleDispose(source);
    wasm_dwarf_dispose(&dwarf);
    free(contents);
    return false;
  }
  if (!bind_dwarf_function_names(source, &dwarf, diagnostics))
    goto fail;
  if (dwarf.line_table_present && !dwarf.line_table_supported)
    diagnostics_note(diagnostics, "[debug-info] input DWARF was safely ignored for source mapping: %s; translation continues",
                     dwarf.line_error != NULL ? dwarf.line_error : "unsupported line-table encoding");
  if (optimization != WASM_INPUT_NONE &&
      (optimization != WASM_INPUT_CLEANUP || needs_binaryen_normalization(source, entry_name))) {
    WasmBinaryMetadata normalized_metadata;
    BinaryenModuleRef normalized =
        normalize_binaryen_module(source, entry_name, &metadata, &normalized_metadata, optimization, diagnostics);
    BinaryenModuleDispose(source);
    if (normalized == NULL) {
      free(contents);
      wasm_dwarf_dispose(&dwarf);
      return false;
    }
    source = normalized;
    metadata = normalized_metadata;
    normalized_input = true;
  }
  if (!read_memory_metadata(source, metadata.memory_count, module, diagnostics))
    goto fail;
  if (!read_tables(source, module, diagnostics))
    goto fail;
  module->data_segment_count = BinaryenGetNumDataSegments(source);
  if (!read_globals(source, module, diagnostics))
    goto fail;
  module->export_count = BinaryenGetNumExports(source);
  module->exports = calloc(module->export_count, sizeof(*module->exports));
  if (module->export_count != 0 && module->exports == NULL)
    goto fail;
  for (index = 0; index < module->export_count; ++index) {
    BinaryenExportRef export_ref = BinaryenGetExportByIndex(source, index);
    BinaryenExternalKind export_kind = BinaryenExportGetKind(export_ref);
    module->exports[index].name = copy_string(BinaryenExportGetName(export_ref));
    module->exports[index].value = copy_string(BinaryenExportGetValue(export_ref));
    module->exports[index].is_function = export_kind == BinaryenExternalFunction();
    module->exports[index].is_global = export_kind == BinaryenExternalGlobal();
    module->exports[index].is_table = export_kind == BinaryenExternalTable();
    if (!module->exports[index].name || !module->exports[index].value)
      goto fail;
  }
  if (contents != NULL)
    tags.file = BinaryenModuleAddDebugInfoFileName(source, "wasm2vircon-expression");
  module->function_count = BinaryenGetNumFunctions(source);
  module->functions = calloc(module->function_count, sizeof(*module->functions));
  if (module->function_count != 0 && module->functions == NULL)
    goto fail;
  for (index = 0; index < module->function_count; ++index) {
    BinaryenFunctionRef function = BinaryenGetFunctionByIndex(source, index);
    WasmFunction *out = &module->functions[index];
    const char *import_module;
    const WasmDwarfFunctionLocation *source_location = NULL;
    DecodeContext context;
    out->index = index;
    out->name = copy_string(BinaryenFunctionGetName(function));
    if (out->name == NULL)
      goto fail;
    const char *export_name = exported_function_name(module, out->name, emit_debug ? entry_name : NULL);
    out->diagnostic_name = copy_string(has_descriptive_function_name(out->name) ? out->name : export_name);
    import_module = BinaryenFunctionImportGetModule(function);
    out->is_import = import_module != NULL && import_module[0] != '\0';
    if (!out->is_import) {
      if (emit_debug) {
        if (usable_debug_name(export_name))
          out->debug_name = export_name;
        else if (usable_debug_name(out->name))
          out->debug_name = out->name;
      }
      /* Cleanup may remove functions, so the new ordinal is not a reliable
       * fallback when the original name could not be matched. */
      source_location = wasm_dwarf_find_function(&dwarf, out->name, normalized_input ? SIZE_MAX : defined_index);
      ++defined_index;
      if (source_location != NULL && source_location->file != NULL) {
        out->source_file = copy_string(source_location->file);
        if (out->source_file == NULL)
          goto fail;
        out->source_line = source_location->line;
        out->source_column = source_location->column;
      }
    }
    context.function_index = out->index;
    context.function_name = out->diagnostic_name;
    context.source_file = out->source_file;
    context.source_line = out->source_line;
    context.source_column = out->source_column;
    context.module = module;
    context.tags = contents != NULL ? &tags : NULL;
    context.binaryen_function = function;
    context.dwarf_function = source_location;
    if (!convert_tuple_type(BinaryenFunctionGetParams(function), &out->params, &out->param_count, diagnostics,
                            &context))
      goto fail;
    out->result = convert_type(BinaryenFunctionGetResults(function));
    if (out->result == WASM_VALUE_OTHER) {
      function_error(diagnostics, &context, "has unsupported result type %s",
                     binaryen_type_name(BinaryenFunctionGetResults(function)));
      goto fail;
    }
    if (out->is_import) {
      out->import_module = copy_string(import_module);
      out->import_name = copy_string(BinaryenFunctionImportGetBase(function));
      if (!out->import_module || !out->import_name)
        goto fail;
      continue;
    }
    out->local_count = BinaryenFunctionGetNumVars(function);
    out->locals = calloc(out->local_count, sizeof(*out->locals));
    if (out->local_count != 0 && out->locals == NULL)
      goto fail;
    for (BinaryenIndex local = 0; local < out->local_count; ++local) {
      out->locals[local] = convert_type(BinaryenFunctionGetVar(function, local));
      if (out->locals[local] == WASM_VALUE_OTHER) {
        function_error(diagnostics, &context, "has unsupported local %u type %s", (unsigned)local,
                       binaryen_type_name(BinaryenFunctionGetVar(function, local)));
        goto fail;
      }
    }
    out->body = convert_expression(BinaryenFunctionGetBody(function), diagnostics, &context, "body");
    if (out->body == NULL)
      goto fail;
    if (emit_debug && !read_debug_local_names(function, out)) {
      diagnostics_error(diagnostics, "out of memory retaining Wasm local names");
      goto fail;
    }
  }
  if (!map_expression_locations(source, (const unsigned char *)contents, &dwarf, &tags, diagnostics))
    goto fail;
  if (contents != NULL && !normalized_input && dwarf.debug_info.size != 0) {
    DwarfVariableContext variables = {
        .dwarf = &dwarf,
        .module = module,
        .ranged_debug = ranged_debug,
        .fixed_stack_pointer = ranged_debug && has_fixed_stack_pointer(module),
    };
    if (!wasm_dwarf_visit_variables(&dwarf, bind_dwarf_variable, &variables)) {
      diagnostics_error(diagnostics, "out of memory retaining DWARF variables");
      goto fail;
    }
  }
  for (index = 0; index < module->function_count; ++index) {
    WasmFunction *function = &module->functions[index];
    if (!ranged_debug && function->debug_locals != NULL)
      discard_mutable_parameter_names(function, function->body);
  }
  if (!read_data_segments(source, module, metadata.active_data_offsets_are_i32_const, diagnostics))
    goto fail;
  if (emit_debug && !disambiguate_debug_names(module, diagnostics))
    goto fail;
  BinaryenModuleDispose(source);
  free(contents);
  free(tags.items);
  wasm_dwarf_dispose(&dwarf);
  return true;
fail:
  free(contents);
  free(tags.items);
  if (source)
    BinaryenModuleDispose(source);
  wasm_dwarf_dispose(&dwarf);
  wasm_module_dispose(module);
  return false;
}

/* Releases all function, expression, export, and data-segment storage. */
void wasm_module_dispose(WasmModule *module) {
  size_t index, slot;
  if (module->functions != NULL)
    for (index = 0; index < module->function_count; ++index) {
      WasmFunction *f = &module->functions[index];
      free(f->name);
      free(f->diagnostic_name);
      free(f->source_file);
      free(f->import_module);
      free(f->import_name);
      free(f->params);
      free(f->locals);
      if (f->debug_locals != NULL)
        for (size_t i = 0; i < f->param_count + f->local_count; ++i)
          free(f->debug_locals[i].name);
      free(f->debug_locals);
      for (size_t i = 0; i < f->debug_variable_count; ++i) {
        free(f->debug_variables[i].name);
        free(f->debug_variables[i].ranges);
      }
      free(f->debug_variables);
      for (size_t i = 0; i < f->debug_scope_count; ++i)
        free(f->debug_scopes[i].ranges);
      free(f->debug_scopes);
      free_expression(f->body);
    }
  if (module->exports != NULL)
    for (index = 0; index < module->export_count; ++index) {
      free(module->exports[index].name);
      free(module->exports[index].value);
    }
  if (module->globals != NULL)
    for (index = 0; index < module->global_count; ++index) {
      free(module->globals[index].name);
      free(module->globals[index].import_module);
    }
  if (module->data_segments != NULL)
    for (index = 0; index < module->data_segment_count; ++index)
      free(module->data_segments[index].bytes);
  if (module->tables != NULL)
    for (index = 0; index < module->table_count; ++index) {
      free(module->tables[index].name);
      if (module->tables[index].slots != NULL)
        for (slot = 0; slot < module->tables[index].initial; ++slot)
          free(module->tables[index].slots[slot]);
      free(module->tables[index].slots);
    }
  free(module->functions);
  free(module->exports);
  free(module->globals);
  free(module->stack_pointer_name);
  free(module->data_segments);
  free(module->tables);
  free(module->table_initialization_error);
  memset(module, 0, sizeof(*module));
}

/* Finds a statically decoded table by its internal Wasm name. */
const WasmTable *wasm_module_find_table(const WasmModule *module, const char *name) {
  size_t index;
  for (index = 0; index < module->table_count; ++index)
    if (name != NULL && strcmp(module->tables[index].name, name) == 0)
      return &module->tables[index];
  return NULL;
}

/* Resolves a global without exposing Binaryen references past the frontend. */
const WasmGlobal *wasm_module_find_global(const WasmModule *module, const char *name) {
  size_t index;
  if (name == NULL)
    return NULL;
  for (index = 0; index < module->global_count; ++index)
    if (strcmp(module->globals[index].name, name) == 0)
      return &module->globals[index];
  return NULL;
}

/* Searches compiler-owned functions by their internal Wasm name. */
const WasmFunction *wasm_module_find_function(const WasmModule *module, const char *name) {
  size_t index;
  for (index = 0; index < module->function_count; ++index)
    if (strcmp(module->functions[index].name, name) == 0)
      return &module->functions[index];
  return NULL;
}
