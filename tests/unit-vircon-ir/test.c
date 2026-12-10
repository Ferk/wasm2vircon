/* Focused checks for structured V32 IR opcode and operand decoding. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diagnostics.h"
#include "vircon_ir.h"

/* Copies a compiler-generated instruction because the append API takes ownership. */
static char *copy_instruction(const char *text) {
  size_t size = strlen(text) + 1;
  char *copy = malloc(size);
  if (copy != NULL)
    memcpy(copy, text, size);
  return copy;
}

/* Appends one test instruction while preserving the ownership contract. */
static bool append_instruction(VirconIrProgram *program, Diagnostics *diagnostics, const char *text) {
  char *copy = copy_instruction(text);
  return copy != NULL && vircon_ir_append_generated_instruction(program, copy, diagnostics);
}

/* Models the semantic address-space annotation supplied by lowering. */
static bool append_linear_instruction(VirconIrProgram *program, Diagnostics *diagnostics, const char *text) {
  if (!append_instruction(program, diagnostics, text))
    return false;
  VirconIrNode *node = &program->nodes[program->count - 1];
  for (size_t i = 0; i < node->operand_count; ++i)
    if (node->operands[i].kind == VIRCON_IR_OPERAND_MEMORY_REGISTER)
      node->operands[i].is_linear_memory = true;
  return true;
}

/* Returns failure after disposing all test-owned compiler state. */
static int fail(VirconIrProgram *program, FILE *diagnostic_stream, int code) {
  vircon_ir_dispose(program);
  fclose(diagnostic_stream);
  return code;
}

/* The two incoming stores have different values, but each predecessor makes
 * R6 equal to its own current [R13] word. The join must merge that relation. */
static bool test_cfg_memory_merges(Diagnostics *diagnostics) {
  VirconIrProgram program;
  vircon_ir_init(&program);
  bool success = false;
  if (!append_instruction(&program, diagnostics, "  jf R2, __other_value") ||
      !append_instruction(&program, diagnostics, "  mov R6, 7") ||
      !append_linear_instruction(&program, diagnostics, "  mov [R13], R6") ||
      !append_instruction(&program, diagnostics, "  jmp __merged_value") ||
      !vircon_ir_append_label(&program, "__other_value", diagnostics) ||
      !append_instruction(&program, diagnostics, "  mov R6, 9") ||
      !append_linear_instruction(&program, diagnostics, "  mov [R13], R6") ||
      !vircon_ir_append_label(&program, "__merged_value", diagnostics) ||
      !append_linear_instruction(&program, diagnostics, "  mov R0, [R13]") ||
      !append_instruction(&program, diagnostics, "  jf R2, __clobbered_value") ||
      !append_instruction(&program, diagnostics, "  mov R6, 11") ||
      !vircon_ir_append_label(&program, "__clobbered_value", diagnostics) ||
      !append_linear_instruction(&program, diagnostics, "  mov R1, [R13]") ||
      !append_instruction(&program, diagnostics, "  call __unknown") ||
      !append_linear_instruction(&program, diagnostics, "  mov R3, [R13]") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  vircon_ir_forward_memory(&program);
  if (program.nodes[8].operands[1].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[8].operands[1].reg != VIRCON_IR_REGISTER_R6 ||
      /* R0 also retains the value across the second branch. */
      program.nodes[12].operands[1].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[12].operands[1].reg != VIRCON_IR_REGISTER_R0 ||
      program.nodes[14].operands[1].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER)
    goto done;
  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_linear_instruction(&program, diagnostics, "  mov [R13], R6") ||
      !vircon_ir_append_label(&program, "__loop_header", diagnostics) ||
      !append_linear_instruction(&program, diagnostics, "  mov R0, [R13]") ||
      !append_instruction(&program, diagnostics, "  mov [R8], R4") ||
      !append_instruction(&program, diagnostics, "  jt R2, __loop_header") ||
      !append_instruction(&program, diagnostics, "  jf R2, __pointer_join") ||
      !append_instruction(&program, diagnostics, "  iadd R13, 1") ||
      !vircon_ir_append_label(&program, "__pointer_join", diagnostics) ||
      !append_linear_instruction(&program, diagnostics, "  mov R1, [R13]") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  vircon_ir_forward_memory(&program);
  success = program.nodes[2].operands[1].kind == VIRCON_IR_OPERAND_MEMORY_REGISTER &&
            program.nodes[8].operands[1].kind == VIRCON_IR_OPERAND_MEMORY_REGISTER;
done:
  vircon_ir_dispose(&program);
  return success;
}

/* Allocation must retain a field value through both arms, preserve the call
 * ABI, and leave genuine spills when simultaneously live scalars exceed the
 * available physical registers. */
static bool test_scalar_allocation(Diagnostics *diagnostics) {
  VirconIrProgram program;
  vircon_ir_init(&program);
  bool success = false;
  if (!append_instruction(&program, diagnostics, "  push BP") ||
      !append_instruction(&program, diagnostics, "  mov BP, SP") ||
      !append_linear_instruction(&program, diagnostics, "  mov R1, [R13]") ||
      !append_instruction(&program, diagnostics, "  mov [BP-1], R1") ||
      !append_instruction(&program, diagnostics, "  jf R2, __scalar_else") ||
      !append_instruction(&program, diagnostics, "  mov R1, 9") ||
      !append_instruction(&program, diagnostics, "  jmp __scalar_join") ||
      !vircon_ir_append_label(&program, "__scalar_else", diagnostics) ||
      !append_instruction(&program, diagnostics, "  mov R1, 11") ||
      !vircon_ir_append_label(&program, "__scalar_join", diagnostics) ||
      !append_instruction(&program, diagnostics, "  mov R0, [BP-1]") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  vircon_ir_allocate_scalars(&program, false);
  if (program.nodes[3].operands[0].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[10].operands[1].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[3].operands[0].reg != program.nodes[10].operands[1].reg)
    goto done;
  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, diagnostics, "  push BP") ||
      !append_instruction(&program, diagnostics, "  mov [BP-1], R1") ||
      !append_instruction(&program, diagnostics, "  call __recursive") ||
      !append_instruction(&program, diagnostics, "  mov R0, [BP-1]") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  vircon_ir_allocate_scalars(&program, false);
  if (program.nodes[1].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[3].operands[1].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER)
    goto done;
  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, diagnostics, "  push BP") ||
      !append_instruction(&program, diagnostics, "  mov R8, 123"))
    goto done;
  for (int i = 1; i <= 20; ++i) {
    char text[64];
    snprintf(text, sizeof(text), "  mov [BP-%d], R1", i);
    if (!append_instruction(&program, diagnostics, text))
      goto done;
  }
  for (int i = 1; i <= 20; ++i) {
    char text[64];
    snprintf(text, sizeof(text), "  mov R2, [BP-%d]", i);
    if (!append_instruction(&program, diagnostics, text) ||
        !append_instruction(&program, diagnostics, "  iadd R0, R2"))
      goto done;
  }
  if (!append_instruction(&program, diagnostics, "  out GPU_DrawingPointX, R8") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  vircon_ir_allocate_scalars(&program, false);
  size_t colored = 0, spilled = 0;
  for (size_t i = 2; i < 22; ++i) {
    const VirconIrOperand *operand = &program.nodes[i].operands[0];
    if (operand->kind == VIRCON_IR_OPERAND_REGISTER) {
      if (operand->reg == VIRCON_IR_REGISTER_R8 || operand->reg > VIRCON_IR_REGISTER_R13)
        goto done;
      ++colored;
    } else {
      ++spilled;
    }
  }
  success = colored != 0 && spilled != 0;
done:
  vircon_ir_dispose(&program);
  return success;
}

/* The middle callee's allocation adds a register write. Its caller must see
 * that write as well as the leaf's transitive clobber. */
static bool test_direct_call_clobbers(Diagnostics *diagnostics) {
  VirconIrProgram program = {0};
  bool success = false;
  for (size_t frame = 0; frame < 3; ++frame) {
    const char *names[] = {"__caller", "__middle", "__leaf"};
    if (!vircon_ir_append_label(&program, names[frame], diagnostics) ||
        !append_instruction(&program, diagnostics, "  push BP") ||
        !append_instruction(&program, diagnostics, "  mov BP, SP"))
      goto done;
    if (frame == 2) {
      if (!append_instruction(&program, diagnostics, "  mov R7, 42"))
        goto done;
    } else if (!append_instruction(&program, diagnostics, "  mov [BP-1], R2") ||
               !append_instruction(&program, diagnostics, frame == 0 ? "  call __middle" : "  call __leaf") ||
               !append_instruction(&program, diagnostics, "  mov R0, [BP-1]"))
      goto done;
    if (!append_instruction(&program, diagnostics, "  mov SP, BP") ||
        !append_instruction(&program, diagnostics, "  pop BP") ||
        !append_instruction(&program, diagnostics, "  ret"))
      goto done;
  }
  if (vircon_ir_allocate_scalars(&program, false) != 0 ||
      vircon_ir_allocate_scalars(&program, true) != 4)
    goto done;
  const VirconIrOperand *caller = &program.nodes[3].operands[0];
  const VirconIrOperand *middle = &program.nodes[12].operands[0];
  if (caller->kind != VIRCON_IR_OPERAND_REGISTER || middle->kind != VIRCON_IR_OPERAND_REGISTER ||
      caller->reg == middle->reg || caller->reg == VIRCON_IR_REGISTER_R7 ||
      middle->reg == VIRCON_IR_REGISTER_R7)
    goto done;

  vircon_ir_dispose(&program);
  if (!vircon_ir_append_label(&program, "__self", diagnostics) ||
      !append_instruction(&program, diagnostics, "  push BP") ||
      !append_instruction(&program, diagnostics, "  mov BP, SP") ||
      !append_instruction(&program, diagnostics, "  mov [BP-1], R2") ||
      !append_instruction(&program, diagnostics, "  call __self") ||
      !append_instruction(&program, diagnostics, "  mov R0, [BP-1]") ||
      !append_instruction(&program, diagnostics, "  mov SP, BP") ||
      !append_instruction(&program, diagnostics, "  pop BP") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  success = vircon_ir_allocate_scalars(&program, true) == 0;
done:
  vircon_ir_dispose(&program);
  return success;
}

static bool test_constant_propagation(Diagnostics *diagnostics) {
  VirconIrProgram program = {0};
  bool success = false;
  if (!append_instruction(&program, diagnostics, "  jf R2, __other") ||
      !append_instruction(&program, diagnostics, "  mov R5, 7") ||
      !append_instruction(&program, diagnostics, "  mov R6, 3") ||
      !append_instruction(&program, diagnostics, "  jmp __join") ||
      !vircon_ir_append_label(&program, "__other", diagnostics) ||
      !append_instruction(&program, diagnostics, "  mov R5, 7") ||
      !append_instruction(&program, diagnostics, "  mov R6, 4") ||
      !vircon_ir_append_label(&program, "__join", diagnostics) ||
      !append_instruction(&program, diagnostics, "  iadd R5, 2") ||
      !append_instruction(&program, diagnostics, "  mov R1, R6") ||
      !append_instruction(&program, diagnostics, "  jt R5, __call") ||
      !append_instruction(&program, diagnostics, "  jf R5, __call") ||
      !vircon_ir_append_label(&program, "__call", diagnostics) ||
      !append_instruction(&program, diagnostics, "  call __external") ||
      !append_instruction(&program, diagnostics, "  mov R0, R5") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  program.nodes[8].debug_file = "fixture.c";
  program.nodes[8].debug_line = 42;
  if (vircon_ir_propagate_constants(&program) != 3 || program.count != 15 ||
      program.nodes[8].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[8].operands[1].immediate != 9 || program.nodes[8].debug_line != 42 ||
      program.nodes[9].operands[1].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[10].opcode != VIRCON_IR_OPCODE_JMP || program.nodes[10].operand_count != 1 ||
      strcmp(program.nodes[10].operands[0].symbol, "__call") != 0 ||
      program.nodes[13].operands[1].kind != VIRCON_IR_OPERAND_REGISTER)
    goto done;

  vircon_ir_dispose(&program);
  if (!append_instruction(&program, diagnostics, "  mov R4, 1") ||
      !vircon_ir_append_label(&program, "__loop", diagnostics) ||
      !append_instruction(&program, diagnostics, "  iadd R4, 1") ||
      !append_instruction(&program, diagnostics, "  jt R2, __loop") ||
      !append_instruction(&program, diagnostics, "  mov R0, R4") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  success = vircon_ir_propagate_constants(&program) == 0;
done:
  vircon_ir_dispose(&program);
  return success;
}

static bool test_dead_register_writes(Diagnostics *diagnostics) {
  VirconIrProgram program = {0};
  bool success = false;
  if (!append_instruction(&program, diagnostics, "  mov R4, 1") ||
      !append_instruction(&program, diagnostics, "  mov R5, R4") ||
      !append_instruction(&program, diagnostics, "  mov R6, 7") ||
      !append_instruction(&program, diagnostics, "  jt R2, __return") ||
      !append_instruction(&program, diagnostics, "  mov R6, 9") ||
      !vircon_ir_append_label(&program, "__return", diagnostics) ||
      !append_instruction(&program, diagnostics, "  mov R0, R6") ||
      !append_instruction(&program, diagnostics, "  mov R1, 8") ||
      !append_instruction(&program, diagnostics, "  mov R3, [R8]") ||
      !append_instruction(&program, diagnostics, "  in R7, 0x300") ||
      !append_instruction(&program, diagnostics, "  idiv R9, R2") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  success = vircon_ir_eliminate_dead_register_writes(&program) == 2 && program.count == 10 &&
            program.nodes[0].operands[1].immediate == 7 &&
            program.nodes[2].operands[1].immediate == 9 &&
            program.nodes[5].operands[0].reg == VIRCON_IR_REGISTER_R1 &&
            program.nodes[6].operands[1].kind == VIRCON_IR_OPERAND_MEMORY_REGISTER &&
            program.nodes[7].opcode == VIRCON_IR_OPCODE_IN && program.nodes[8].opcode == VIRCON_IR_OPCODE_IDIV;
done:
  vircon_ir_dispose(&program);
  return success;
}

static bool test_spill_compaction(Diagnostics *diagnostics) {
  VirconIrProgram program = {0};
  bool success = false;
  if (!append_instruction(&program, diagnostics, "  push BP") ||
      !append_instruction(&program, diagnostics, "  mov BP, SP") ||
      !append_instruction(&program, diagnostics, "  isub SP, 8") ||
      !append_instruction(&program, diagnostics, "  mov [BP-1], R0") ||
      !append_instruction(&program, diagnostics, "  mov [BP-4], R2") ||
      !append_instruction(&program, diagnostics, "  mov [BP-6], R3") ||
      !append_instruction(&program, diagnostics, "  mov [SP+1], R2") ||
      !append_instruction(&program, diagnostics, "  mov R0, [BP-6]") ||
      !append_instruction(&program, diagnostics, "  mov SP, BP") ||
      !append_instruction(&program, diagnostics, "  pop BP") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  program.nodes[2].frame_reservation = true;
  program.nodes[2].frame_local_words = 2;
  program.nodes[2].frame_outgoing_words = 2;
  program.native_stack_observable = true;
  if (vircon_ir_compact_spills(&program) != 0 || program.nodes[2].operands[1].immediate != 8)
    goto done;
  program.native_stack_observable = false;
  if (vircon_ir_compact_spills(&program) != 2 || program.nodes[2].operands[1].immediate != 6 ||
      program.nodes[3].operands[0].displacement != -1 || program.nodes[4].operands[0].displacement != -3 ||
      program.nodes[5].operands[0].displacement != -4 || program.nodes[6].operands[0].displacement != 1 ||
      program.nodes[7].operands[1].displacement != -4 || vircon_ir_compact_spills(&program) != 0)
    goto done;

  vircon_ir_dispose(&program);
  if (!append_instruction(&program, diagnostics, "  push BP") ||
      !append_instruction(&program, diagnostics, "  mov BP, SP") ||
      !append_instruction(&program, diagnostics, "  isub SP, 8") ||
      !append_instruction(&program, diagnostics, "  mov R0, BP") ||
      !append_instruction(&program, diagnostics, "  mov SP, BP") ||
      !append_instruction(&program, diagnostics, "  pop BP") ||
      !append_instruction(&program, diagnostics, "  ret"))
    goto done;
  program.nodes[2].frame_reservation = true;
  if (vircon_ir_compact_spills(&program) != 0)
    goto done;
  program.nodes[3].operands[1].reg = VIRCON_IR_REGISTER_R1;
  success = vircon_ir_compact_spills(&program) == 8 && program.count == 6 &&
            program.nodes[2].opcode == VIRCON_IR_OPCODE_MOV && program.nodes[2].operands[0].reg == VIRCON_IR_REGISTER_R0;
done:
  vircon_ir_dispose(&program);
  return success;
}

/* Verifies that generated target operations become structured, typed nodes. */
int main(void) {
  Diagnostics diagnostics;
  VirconIrProgram program;
  const VirconIrNode *node;
  const VirconIrOperand direct_operands[2] = {
      {.kind = VIRCON_IR_OPERAND_REGISTER, .reg = VIRCON_IR_REGISTER_R2},
      {.kind = VIRCON_IR_OPERAND_IMMEDIATE,
       .immediate = 7,
       .integer_format = VIRCON_IR_INTEGER_UNSIGNED_DECIMAL}};
  FILE *diagnostic_stream = tmpfile();

  if (diagnostic_stream == NULL)
    return 1;
  diagnostics_init(&diagnostics, diagnostic_stream);
  if (!test_scalar_allocation(&diagnostics) || !test_cfg_memory_merges(&diagnostics) ||
      !test_constant_propagation(&diagnostics) || !test_dead_register_writes(&diagnostics) ||
      !test_direct_call_clobbers(&diagnostics) || !test_spill_compaction(&diagnostics)) {
    fclose(diagnostic_stream);
    return 26;
  }
  vircon_ir_init(&program);

  if (!append_instruction(&program, &diagnostics, "  mov R1, 0xFFFFFFFF") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-3], R1") ||
      !append_instruction(&program, &diagnostics, "  mov [SP+0], R1") ||
      !append_instruction(&program, &diagnostics, "  mov R0, [1016384]") ||
      !append_instruction(&program, &diagnostics, "  out GPU_Command, GPUCommand_ClearScreen") ||
      !append_instruction(&program, &diagnostics, "  hlt  ; Wasm memory/unreachable trap") ||
      !vircon_ir_append_label(&program, "__test_label", &diagnostics) ||
      !vircon_ir_append_pointer(&program, "__test_target", &diagnostics) ||
      !vircon_ir_append_instruction(&program, VIRCON_IR_OPCODE_IADD, direct_operands, 2, NULL, &diagnostics))
    return fail(&program, diagnostic_stream, 2);

  node = &program.nodes[0];
  if (node->kind != VIRCON_IR_NODE_INSTRUCTION || node->opcode != VIRCON_IR_OPCODE_MOV ||
      node->operand_count != 2 || node->operands[0].kind != VIRCON_IR_OPERAND_REGISTER ||
      node->operands[0].reg != VIRCON_IR_REGISTER_R1 ||
      node->operands[1].kind != VIRCON_IR_OPERAND_IMMEDIATE || node->operands[1].immediate != UINT32_MAX ||
      node->operands[1].integer_format != VIRCON_IR_INTEGER_HEXADECIMAL ||
      node->operands[1].hexadecimal_digits != 8)
    return fail(&program, diagnostic_stream, 3);

  node = &program.nodes[1];
  if (node->operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      node->operands[0].reg != VIRCON_IR_REGISTER_BP || !node->operands[0].has_displacement ||
      node->operands[0].displacement != -3 || node->operands[1].reg != VIRCON_IR_REGISTER_R1)
    return fail(&program, diagnostic_stream, 4);

  node = &program.nodes[2];
  if (node->operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      node->operands[0].reg != VIRCON_IR_REGISTER_SP || !node->operands[0].has_displacement ||
      node->operands[0].displacement != 0)
    return fail(&program, diagnostic_stream, 5);

  node = &program.nodes[3];
  if (node->operands[1].kind != VIRCON_IR_OPERAND_MEMORY_ABSOLUTE ||
      node->operands[1].immediate != UINT32_C(1016384))
    return fail(&program, diagnostic_stream, 6);

  node = &program.nodes[4];
  if (node->opcode != VIRCON_IR_OPCODE_OUT || node->operands[0].kind != VIRCON_IR_OPERAND_SYMBOL ||
      strcmp(node->operands[0].symbol, "GPU_Command") != 0 ||
      strcmp(node->operands[1].symbol, "GPUCommand_ClearScreen") != 0)
    return fail(&program, diagnostic_stream, 7);

  node = &program.nodes[5];
  if (node->opcode != VIRCON_IR_OPCODE_HLT || node->comment == NULL ||
      strcmp(node->comment, "Wasm memory/unreachable trap") != 0)
    return fail(&program, diagnostic_stream, 8);
  if (program.nodes[6].kind != VIRCON_IR_NODE_LABEL || strcmp(program.nodes[6].name, "__test_label") != 0 ||
      program.nodes[7].kind != VIRCON_IR_NODE_POINTER || strcmp(program.nodes[7].name, "__test_target") != 0)
    return fail(&program, diagnostic_stream, 9);
  if (program.nodes[8].kind != VIRCON_IR_NODE_INSTRUCTION ||
      program.nodes[8].opcode != VIRCON_IR_OPCODE_IADD ||
      program.nodes[8].operands[0].reg != VIRCON_IR_REGISTER_R2 || program.nodes[8].operands[1].immediate != 7)
    return fail(&program, diagnostic_stream, 10);

  if (append_instruction(&program, &diagnostics, "  imaginary R1") || diagnostics.errors != 1)
    return fail(&program, diagnostic_stream, 11);

  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, &diagnostics, "  mov [BP-1], R1") ||
      !append_instruction(&program, &diagnostics, "  mov R1, [BP-1]") ||
      !append_instruction(&program, &diagnostics, "  iadd R1, 1") ||
      !append_instruction(&program, &diagnostics, "  mov R1, [BP-1]") ||
      !vircon_ir_append_label(&program, "__copy_join", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  mov R1, [BP-1]"))
    return fail(&program, diagnostic_stream, 12);
  vircon_ir_optimize_local(&program);
  if (program.count != 5 || program.nodes[0].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[1].opcode != VIRCON_IR_OPCODE_IADD || program.nodes[2].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[3].kind != VIRCON_IR_NODE_LABEL || program.nodes[4].opcode != VIRCON_IR_OPCODE_MOV)
    return fail(&program, diagnostic_stream, 13);

  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, &diagnostics, "  mov R1, 40") ||
      !append_instruction(&program, &diagnostics, "  iadd R1, 2") ||
      !append_instruction(&program, &diagnostics, "  imul R1, 3") ||
      !append_instruction(&program, &diagnostics, "  ieq R1, 126") ||
      !append_instruction(&program, &diagnostics, "  mov R2, -1") ||
      !append_instruction(&program, &diagnostics, "  ilt R2, 0") ||
      !append_instruction(&program, &diagnostics, "  mov R3, 8") ||
      !append_instruction(&program, &diagnostics, "  and R3, 0") ||
      !append_instruction(&program, &diagnostics, "  imul R3, 4") ||
      !vircon_ir_append_label(&program, "__constant_join", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  iadd R1, 1"))
    return fail(&program, diagnostic_stream, 14);
  vircon_ir_optimize_local(&program);
  if (program.count != 5 || program.nodes[0].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[0].operands[1].kind != VIRCON_IR_OPERAND_IMMEDIATE ||
      program.nodes[0].operands[1].immediate != 1 || program.nodes[1].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[1].operands[1].kind != VIRCON_IR_OPERAND_IMMEDIATE ||
      program.nodes[1].operands[1].immediate != 1 || program.nodes[2].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[2].operands[1].kind != VIRCON_IR_OPERAND_IMMEDIATE ||
      program.nodes[2].operands[1].immediate != 0 || program.nodes[3].kind != VIRCON_IR_NODE_LABEL ||
      program.nodes[4].opcode != VIRCON_IR_OPCODE_IADD)
    return fail(&program, diagnostic_stream, 15);

  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, &diagnostics, "  mov R1, 7") ||
      !append_instruction(&program, &diagnostics, "  mov [1000000], R1") ||
      !append_instruction(&program, &diagnostics, "  mov R1, 7") ||
      !append_instruction(&program, &diagnostics, "  mov [1000001], R1") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-1], R1") ||
      !append_instruction(&program, &diagnostics, "  mov R2, [BP-1]") ||
      !append_instruction(&program, &diagnostics, "  mov R1, R2") ||
      !append_instruction(&program, &diagnostics, "  ret"))
    return fail(&program, diagnostic_stream, 16);
  vircon_ir_optimize_local(&program);
  if (program.count != 6 || program.nodes[0].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[0].operands[0].reg != VIRCON_IR_REGISTER_R1 ||
      program.nodes[0].operands[1].kind != VIRCON_IR_OPERAND_IMMEDIATE ||
      program.nodes[0].operands[1].immediate != 7 || program.nodes[1].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[1].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_ABSOLUTE ||
      program.nodes[2].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[2].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_ABSOLUTE ||
      program.nodes[3].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[3].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[4].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[4].operands[0].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[4].operands[0].reg != VIRCON_IR_REGISTER_R2 ||
      program.nodes[4].operands[1].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[4].operands[1].reg != VIRCON_IR_REGISTER_R1 || program.nodes[5].opcode != VIRCON_IR_OPCODE_RET)
    return fail(&program, diagnostic_stream, 17);

  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, &diagnostics, "  mov R1, 7") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-1], R1") ||
      !append_instruction(&program, &diagnostics, "  mov [R4], R0") ||
      !append_instruction(&program, &diagnostics, "  mov R2, [BP-1]") ||
      !append_instruction(&program, &diagnostics, "  ret"))
    return fail(&program, diagnostic_stream, 18);
  vircon_ir_optimize_local(&program);
  if (program.count != 5 || program.nodes[3].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[3].operands[1].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[3].operands[1].reg != VIRCON_IR_REGISTER_BP ||
      !program.nodes[3].operands[1].has_displacement || program.nodes[3].operands[1].displacement != -1)
    return fail(&program, diagnostic_stream, 19);

  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, &diagnostics, "  mov R1, 1") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-3], R1") ||
      !append_instruction(&program, &diagnostics, "  mov R2, 2") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-3], R2") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-4], R1") ||
      !vircon_ir_append_label(&program, "__frame_live", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  mov R3, [BP-4]") ||
      !append_instruction(&program, &diagnostics, "  ret"))
    return fail(&program, diagnostic_stream, 20);
  vircon_ir_eliminate_dead_frame_stores(&program);
  if (program.count != 6 || program.nodes[0].operands[1].immediate != 1 ||
      program.nodes[1].operands[1].immediate != 2 ||
      program.nodes[2].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[2].operands[0].displacement != -4 || program.nodes[3].kind != VIRCON_IR_NODE_LABEL ||
      program.nodes[4].opcode != VIRCON_IR_OPCODE_MOV ||
      program.nodes[4].operands[1].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[4].operands[1].displacement != -4 || program.nodes[5].opcode != VIRCON_IR_OPCODE_RET)
    return fail(&program, diagnostic_stream, 21);

  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, &diagnostics, "  mov R1, 1") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-1], R1") ||
      !append_instruction(&program, &diagnostics, "  jt R2, __frame_then") ||
      !append_instruction(&program, &diagnostics, "  mov R3, 2") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-1], R3") ||
      !append_instruction(&program, &diagnostics, "  jmp __frame_join") ||
      !vircon_ir_append_label(&program, "__frame_then", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  mov R4, 3") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-1], R4") ||
      !vircon_ir_append_label(&program, "__frame_join", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  mov R0, [BP-1]") ||
      !append_instruction(&program, &diagnostics, "  ret") ||
      !vircon_ir_append_label(&program, "__indirect_function", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  mov [BP-2], R5") ||
      !append_instruction(&program, &diagnostics, "  jmp R6") ||
      !vircon_ir_append_label(&program, "__indirect_target", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  mov R0, [BP-2]") ||
      !append_instruction(&program, &diagnostics, "  ret") ||
      !vircon_ir_append_label(&program, "__following_function", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  mov [BP-3], R7") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-3], R8") ||
      !append_instruction(&program, &diagnostics, "  mov R0, [BP-3]") ||
      !append_instruction(&program, &diagnostics, "  ret"))
    return fail(&program, diagnostic_stream, 22);
  vircon_ir_eliminate_dead_frame_stores(&program);
  if (program.count != 21 || program.nodes[1].opcode != VIRCON_IR_OPCODE_JT ||
      program.nodes[1].operands[1].kind != VIRCON_IR_OPERAND_SYMBOL ||
      strcmp(program.nodes[1].operands[1].symbol, "__frame_then") != 0 ||
      program.nodes[3].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[3].operands[0].displacement != -1 ||
      program.nodes[7].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[7].operands[0].displacement != -1 ||
      program.nodes[12].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[12].operands[0].displacement != -2 ||
      program.nodes[18].operands[0].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[18].operands[0].displacement != -3)
    return fail(&program, diagnostic_stream, 23);

  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_linear_instruction(&program, &diagnostics, "  mov [R13], R1") ||
      !append_instruction(&program, &diagnostics, "  mov [BP-1], R2") ||
      !append_linear_instruction(&program, &diagnostics, "  mov R2, [R13]") ||
      !append_linear_instruction(&program, &diagnostics, "  mov R3, [R13+1]") ||
      !append_linear_instruction(&program, &diagnostics, "  mov [R13+2], R4") ||
      !append_linear_instruction(&program, &diagnostics, "  mov R5, [R13+1]") ||
      !append_linear_instruction(&program, &diagnostics, "  mov [R13+1], R4") ||
      !append_linear_instruction(&program, &diagnostics, "  mov R6, [R13+1]") ||
      !append_instruction(&program, &diagnostics, "  iadd R13, 1") ||
      !append_linear_instruction(&program, &diagnostics, "  mov R7, [R13]") ||
      !append_instruction(&program, &diagnostics, "  mov [R8], R1") ||
      !append_linear_instruction(&program, &diagnostics, "  mov R0, [R13]") ||
      !append_instruction(&program, &diagnostics, "  call __unknown_memory_writer") ||
      !append_linear_instruction(&program, &diagnostics, "  mov R1, [R13]") ||
      !vircon_ir_append_label(&program, "__memory_join", &diagnostics) ||
      !append_linear_instruction(&program, &diagnostics, "  mov R2, [R13]"))
    return fail(&program, diagnostic_stream, 24);
  vircon_ir_optimize_local(&program);
  if (program.count != 16 ||
      program.nodes[2].operands[1].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[2].operands[1].reg != VIRCON_IR_REGISTER_R1 ||
      program.nodes[5].operands[1].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[5].operands[1].reg != VIRCON_IR_REGISTER_R3 ||
      program.nodes[7].operands[1].kind != VIRCON_IR_OPERAND_REGISTER ||
      program.nodes[7].operands[1].reg != VIRCON_IR_REGISTER_R4 ||
      program.nodes[9].operands[1].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[11].operands[1].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[13].operands[1].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER ||
      program.nodes[15].operands[1].kind != VIRCON_IR_OPERAND_MEMORY_REGISTER)
    return fail(&program, diagnostic_stream, 25);

  vircon_ir_dispose(&program);
  vircon_ir_init(&program);
  if (!append_instruction(&program, &diagnostics, "  jmp __target") ||
      vircon_ir_check(&program, "test", &diagnostics) ||
      !vircon_ir_append_label(&program, "__target", &diagnostics) ||
      !append_instruction(&program, &diagnostics, "  ret") ||
      !vircon_ir_check(&program, "test", &diagnostics) ||
      !vircon_ir_append_label(&program, "__target", &diagnostics) ||
      vircon_ir_check(&program, "test", &diagnostics))
    return fail(&program, diagnostic_stream, 26);
  vircon_ir_dispose(&program);
  fclose(diagnostic_stream);
  return 0;
}
