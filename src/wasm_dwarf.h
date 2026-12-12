/*
 * Bounded WebAssembly custom-section and DWARF line-table handling.
 *
 * This module does not decode Wasm instructions. It extracts source-line
 * metadata from debug custom sections and builds a Binaryen-safe view that
 * omits only DWARF sections known to be irrelevant to core Wasm semantics.
 */

#ifndef WASM2VIRCON_WASM_DWARF_H
#define WASM2VIRCON_WASM_DWARF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "diagnostics.h"
#include "wasm_offsets.h"

bool wasm_read_code_spans(const unsigned char *bytes, size_t size, size_t *code_offset,
                          WasmCodeSpan **spans, size_t *span_count, Diagnostics *diagnostics);

/* Best source location found for one original defined-function ordinal. */
typedef struct WasmDwarfFunctionLocation {
  size_t defined_function_index;
  WasmCodeSpan body;
  char *function_name;
  char *file;
  uint32_t line;
  uint32_t column;
} WasmDwarfFunctionLocation;

/* DWARF line-program row with an address relative to the Wasm code payload. */
typedef struct WasmDwarfLineRow {
  uint32_t address, line, column;
  char *file;
  bool end_sequence, is_statement;
  size_t sequence;
  const struct WasmDwarfLineRow *statement;
} WasmDwarfLineRow;

typedef struct WasmDwarfSection {
  const unsigned char *bytes;
  size_t size;
} WasmDwarfSection;

/* DWARF metadata retained outside Binaryen-owned module state. */
typedef struct WasmDwarfInfo {
  bool present;
  bool line_table_present;
  bool line_table_supported;
  uint16_t line_version;
  char *line_error;
  char **section_names;
  size_t section_count;
  WasmDwarfFunctionLocation *functions;
  size_t function_count;
  WasmDwarfLineRow *rows;
  size_t row_count;
  size_t code_offset;
  /* Borrow the original bytes until frontend decoding completes. */
  WasmDwarfSection debug_info, debug_abbrev, debug_str, debug_loc, debug_ranges;
} WasmDwarfInfo;

typedef enum WasmDwarfScalarKind {
  WASM_DWARF_SIGNED, WASM_DWARF_UNSIGNED, WASM_DWARF_FLOAT, WASM_DWARF_I64
} WasmDwarfScalarKind;

typedef struct WasmDwarfScope {
  WasmCodeSpan *ranges;
  size_t range_count;
  size_t die_offset;
} WasmDwarfScope;

typedef struct WasmDwarfVariable {
  WasmCodeSpan body;
  size_t die_offset;
  const char *name;
  WasmDwarfScalarKind kind;
  bool is_parameter;
  /* The enclosing lexical blocks, from outermost to innermost. */
  const WasmDwarfScope *scopes;
  size_t scope_count;
  uint32_t visible_from;
  uint32_t frame_local;
  bool inline_location;
} WasmDwarfVariable;

typedef bool (*WasmDwarfVariableVisitor)(void *context, const WasmDwarfVariable *variable,
                                         WasmCodeSpan range, uint32_t local, const int32_t *frame_offset);
/* Visits direct Wasm-local locations and simple frame-relative locations. */
bool wasm_dwarf_visit_variables(const WasmDwarfInfo *info, WasmDwarfVariableVisitor visit, void *context);

/* Builds a byte-for-byte core/custom module view with DWARF sections omitted. */
bool wasm_dwarf_prepare_input(const char *contents, size_t size, char **filtered, size_t *filtered_size,
                              WasmDwarfInfo *info, Diagnostics *diagnostics);
/* Associates original function locations with names before Binaryen cleanup. */
bool wasm_dwarf_set_function_name(WasmDwarfInfo *info, size_t defined_index, const char *name,
                                  Diagnostics *diagnostics);
/* Finds a source location by retained function name, then stable ordinal. */
const WasmDwarfFunctionLocation *wasm_dwarf_find_function(const WasmDwarfInfo *info, const char *name,
                                                          size_t defined_index);
/* Releases all section, function-name, and source-path storage. */
void wasm_dwarf_dispose(WasmDwarfInfo *info);

#endif
