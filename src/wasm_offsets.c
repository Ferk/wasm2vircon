/* Verify offsets for debug information without modifying or executing Wasm. */

#include "wasm_offsets.h"

#include <stdint.h>
#include <string.h>

static bool read_byte(WasmBodyCursor *body, unsigned char *byte) {
  if (body->offset == body->size)
    return false;
  *byte = body->bytes[body->offset++];
  return true;
}

/* Return the value as an unsigned bit pattern, sign extending signed fields. */
static bool read_leb(WasmBodyCursor *body, unsigned width, bool sign, uint64_t *value) {
  *value = 0;
  for (unsigned shift = 0; shift < width; shift += 7) {
    unsigned char byte;
    if (!read_byte(body, &byte))
      return false;
    unsigned payload = byte & 0x7f;
    unsigned remaining = width - shift;
    if (remaining < 7) {
      unsigned mask = (1u << remaining) - 1;
      unsigned padding = sign && (payload & (1u << (remaining - 1))) ? 0x7f ^ mask : 0;
      if ((payload & ~mask) != padding || (byte & 0x80))
        return false;
    }
    *value |= (uint64_t)payload << shift;
    if (!(byte & 0x80)) {
      if (sign && (byte & 0x40) && shift + 7 < 64)
        *value |= UINT64_MAX << (shift + 7);
      return true;
    }
  }
  return false;
}

static bool match_leb(WasmBodyCursor *original, WasmBodyCursor *encoded, unsigned width, bool sign, uint64_t *value) {
  uint64_t other;
  return read_leb(original, width, sign, value) && read_leb(encoded, width, sign, &other) && *value == other;
}

static bool match_bytes(WasmBodyCursor *original, WasmBodyCursor *encoded, size_t size) {
  if (size > original->size - original->offset || size > encoded->size - encoded->offset ||
      memcmp(original->bytes + original->offset, encoded->bytes + encoded->offset, size) != 0)
    return false;
  original->offset += size;
  encoded->offset += size;
  return true;
}

typedef struct WasmLocalRun {
  uint64_t groups, count;
  unsigned char type;
} WasmLocalRun;

static bool read_local_run(WasmBodyCursor *body, WasmLocalRun *run) {
  while (run->count == 0 && run->groups != 0) {
    --run->groups;
    /* Scalar i32, i64, f32 and f64 have single-byte type encodings. */
    if (!read_leb(body, 32, false, &run->count) || !read_byte(body, &run->type) ||
        run->type < 0x7c || run->type > 0x7f)
      return false;
  }
  return true;
}

static bool match_locals(WasmBodyCursor *original, WasmBodyCursor *encoded) {
  WasmLocalRun a = {0}, b = {0};
  if (!read_leb(original, 32, false, &a.groups) || !read_leb(encoded, 32, false, &b.groups))
    return false;
  for (;;) {
    if (!read_local_run(original, &a) || !read_local_run(encoded, &b))
      return false;
    if (a.count == 0 || b.count == 0)
      return a.count == b.count;
    if (a.type != b.type)
      return false;
    uint64_t count = a.count < b.count ? a.count : b.count;
    a.count -= count;
    b.count -= count;
  }
}

static bool match_instruction(WasmBodyCursor *original, WasmBodyCursor *encoded) {
  if (!match_bytes(original, encoded, 1))
    return false;
  unsigned opcode = original->bytes[original->offset - 1];
  uint64_t value;
  if (opcode >= 0x45 && opcode <= 0xc4)
    return true; /* Scalar numeric operations without immediates. */
  if (opcode >= 0x28 && opcode <= 0x3e) {
    /* Memory32 memarg: alignment flags followed by the unsigned offset.
     * Bit 6 introduces an explicit memory index in multi-memory. */
    return match_leb(original, encoded, 32, false, &value) && value < 0x40 &&
           match_leb(original, encoded, 32, false, &value);
  }
  switch (opcode) {
    case 0x00: /* unreachable */
    case 0x01: /* nop */
    case 0x05: /* else */
    case 0x0b: /* end */
    case 0x0f: /* return */
    case 0x1a: /* drop */
    case 0x1b: /* select */
      return true;
    case 0x02: /* block */
    case 0x03: /* loop */
    case 0x04: /* if */
      /* Type index, empty block, or single scalar result type. */
      return match_leb(original, encoded, 33, true, &value) &&
             (value <= UINT32_MAX || value == UINT64_MAX - 63 || value >= UINT64_MAX - 3);
    case 0x0c: /* br */
    case 0x0d: /* br_if */
    case 0x10: /* call */
    case 0x20: /* local.get */
    case 0x21: /* local.set */
    case 0x22: /* local.tee */
    case 0x23: /* global.get */
    case 0x24: /* global.set */
    case 0x3f: /* memory.size */
    case 0x40: /* memory.grow */
      return match_leb(original, encoded, 32, false, &value);
    case 0x0e: { /* br_table with a default target after all indexed targets */
      uint64_t count;
      if (!match_leb(original, encoded, 32, false, &count))
        return false;
      for (uint64_t i = 0; i <= count; ++i)
        if (!match_leb(original, encoded, 32, false, &value))
          return false;
      return true;
    }
    case 0x11: /* call_indirect: type index and table index */
      return match_leb(original, encoded, 32, false, &value) && match_leb(original, encoded, 32, false, &value);
    case 0x41: /* i32.const */
    case 0x42: /* i64.const */
      return match_leb(original, encoded, opcode == 0x41 ? 32 : 64, true, &value);
    case 0x43: /* f32.const */
    case 0x44: /* f64.const */
      return match_bytes(original, encoded, opcode == 0x43 ? 4 : 8);
    case 0xfc: /* Saturating float-to-integer conversions have no further immediates. */
      return match_leb(original, encoded, 32, false, &value) && value <= 7;
    default:
      return false;
  }
}

bool wasm_match_code_offsets(WasmOffsetMatch *match, const unsigned char *original, size_t original_size,
                             const unsigned char *encoded, size_t encoded_size) {
  *match = (WasmOffsetMatch){
      .original = {original, original_size, 0},
      .encoded = {encoded, encoded_size, 0},
      .identical = original_size == encoded_size && memcmp(original, encoded, original_size) == 0,
  };
  if (match->identical)
    return true;
  if (!match_locals(&match->original, &match->encoded))
    return false;
  /* Prove the whole body agrees before publishing any source locations. */
  WasmBodyCursor a = match->original, b = match->encoded;
  while (a.offset < a.size && b.offset < b.size)
    if (!match_instruction(&a, &b))
      return false;
  return a.offset == a.size && b.offset == b.size;
}

bool wasm_original_code_offset(WasmOffsetMatch *match, size_t encoded_offset, size_t *original_offset) {
  if (encoded_offset >= match->encoded.size)
    return false;
  if (match->identical) {
    *original_offset = encoded_offset;
    return true;
  }
  while (match->encoded.offset < encoded_offset)
    if (!match_instruction(&match->original, &match->encoded))
      return false;
  if (match->encoded.offset != encoded_offset)
    return false;
  *original_offset = match->original.offset;
  return true;
}
