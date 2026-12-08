# WebAssembly DWARF input

Keep debug information in the linked Wasm module to use source filenames and
line numbers in compiler diagnostics and v32sim. The reader decodes DWARF32
`.debug_line` versions 2 through 4 with Wasm code-section-relative addresses.
Unsupported encodings, including compressed `.zdebug_line`, can still be
translated. A `[debug-info]` diagnostic explains why source locations were
unavailable.

Run `wasm2vircon --report-profile game.wasm` to see which debug sections were
present, the source anchor chosen for each function, and the original line rows
with code-section payload offsets. Those offsets refer to the input Wasm before
any Binaryen normalization.

## Debugging in v32sim

```sh
wasm2vircon -g game.wasm -o game.asm
v32as -g -o game.vbin game.asm
packrom -o game.v32 game.xml
v32sim --cart-c-debug game.vbin.debug game.v32
```

The ROM XML should refer to `game.vbin` as its cartridge binary. In v32sim,
set a breakpoint with `break FILE:LINE`, run `continue`, and use `bt` to see
the generated function name. Use `set mode = src` and `step` to advance to the
next mapped statement or function. Source paths come from the input line
table. Keep the corresponding source files accessible when using v32sim's
source display.

`-g` emits statement locations when original Wasm instruction offsets can be
verified. wasm2vircon temporarily tags Binaryen expressions, reads their
encoded offsets from Binaryen's source-map writer, and checks the entire
function body. The comparison accepts identical bodies and supported scalar
instruction sequences with equal decoded operands. It handles padded
immediates in linked Clang output and equivalent grouping of locals.
Statement locations carry across instructions on the same source line, so
stepping works when the first expression is folded into a later operation.

Functions whose instructions or operands change, or whose different
encodings cannot be verified, keep their function-entry anchors. Startup and
shared runtime code have no source location. Variable inspection still
requires DWARF variable and location records.

With `-g`, a function uses its export name or retained Wasm name when it is
a unique debugger identifier. Missing, unsupported, or ambiguous names
use `wasm_function_INDEX`. With DWARF, use `break NAME` at the debugger
prompt. A stripped build still has named code symbols in the assembler's
`.vbin.sym` sidecar, which v32sim can use with `--expect-reach=NAME`.
`-g0` disables the records and is the default. The flag is independent of
optimization levels.
The official assembler accepts the annotated assembly. Debug names and
records leave the assembled program bytes identical.
