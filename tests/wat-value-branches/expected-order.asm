# A taken value branch assigns 7 and jumps past the ordinary fallthrough copy.
__wasm_function_0:
mov R1, 0x00000007
mov R8, R1
jmp __wasm_block_end_
mov R1, 0x00000009
mov R8, R1
__wasm_block_end_
