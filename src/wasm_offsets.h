#ifndef WASM2VIRCON_WASM_OFFSETS_H
#define WASM2VIRCON_WASM_OFFSETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Half-open range relative to the Wasm code-section payload. */
typedef struct WasmCodeSpan {
  uint32_t start, end;
} WasmCodeSpan;

typedef struct WasmBodyCursor {
  const unsigned char *bytes;
  size_t size, offset;
} WasmBodyCursor;

/* A verified pair of bodies, with cursors at the next instruction to compare. */
typedef struct WasmOffsetMatch {
  WasmBodyCursor original, encoded;
  bool identical;
} WasmOffsetMatch;

bool wasm_match_code_offsets(WasmOffsetMatch *match, const unsigned char *original, size_t original_size,
                             const unsigned char *encoded, size_t encoded_size);
/* Queries must be in ascending encoded order. Only instruction starts map. */
bool wasm_original_code_offset(WasmOffsetMatch *match, size_t encoded_offset, size_t *original_offset);

#endif
