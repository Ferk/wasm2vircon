/* Public boundary from compiler-owned V32 IR to textual Vircon32 assembly. */

#ifndef WASM2VIRCON_EMITTER_H
#define WASM2VIRCON_EMITTER_H

#include "diagnostics.h"
#include "vircon_ir.h"

typedef struct DebugPrefixMap {
  const char *from;
  size_t from_length;
  const char *to;
} DebugPrefixMap;

typedef struct DebugPrefixMaps {
  DebugPrefixMap *items;
  size_t count;
} DebugPrefixMaps;

/* Writes program to path, reporting a file error through diagnostics. */
bool emit_vircon_assembly(const VirconIrProgram *program, const char *path,
                          const DebugPrefixMaps *maps, Diagnostics *diagnostics);
/* Writes an assembly-shaped IR snapshot with compiler metadata. */
bool write_vircon_ir_dump(FILE *stream, const VirconIrProgram *program, const char *stage,
                          const DebugPrefixMaps *maps);

#endif
