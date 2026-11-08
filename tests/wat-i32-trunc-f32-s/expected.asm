feq R2, R1
jf R2, __wasm_trap
flt R2, -2147483648.0
jt R2, __wasm_trap
fge R2, 2147483648.0
jt R2, __wasm_trap
cfi R1
