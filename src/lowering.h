/* Public boundary from validated VirconWasm to compiler-owned V32 IR. */

#ifndef WASM2VIRCON_LOWERING_H
#define WASM2VIRCON_LOWERING_H
#include "diagnostics.h"
#include "validator.h"
#include "vircon_ir.h"
typedef struct LoweringOptions {
  bool emit_debug;
  bool stable_debug_locals;
  bool optimization_remarks;
  bool disable_loop_versioning;
  bool trim_frames;
} LoweringOptions;
/* Computes the baseline BP-relative word offset of a Wasm parameter or local. */
int vircon_frame_slot(const WasmFunction *function, uint32_t index);

/* Lowers one validated module without exposing Binaryen to the backend. */
bool lower_module_to_vircon_ir(const ValidatedModule *module, VirconIrProgram *program,
                                const LoweringOptions *options, Diagnostics *diagnostics);
#endif
