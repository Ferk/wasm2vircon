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

For a code-only cartridge with no textures or sounds, the
[build recipe](../tools/build-debug-cartridge.cmake) runs the first three
commands and asks v32as to generate the ROM XML:

```sh
cmake -DINPUT=game.wasm -DOUTPUT=build/game.v32 -P tools/build-debug-cartridge.cmake
v32sim build/game.v32
```

It keeps `game.asm`, `game.vbin`, `game.xml`, and the debugger sidecars
beside `game.v32`. If you omit `OUTPUT`, the cartridge goes in the current
directory with the input's stem. The recipe is also installed under the
wasm2vircon documentation directory in `tools/`.
Use `-DWASM2VIRCON=...`, `-DV32AS=...`, and `-DPACKROM=...` to override
tool discovery, and pass extra compiler arguments as a CMake list in
`WASM2VIRCON_OPTIONS`.

For a cartridge with assets, use the manual commands above with your own
ROM XML. Set its binary entry to the generated `game.vbin`, relative to the
XML file, and retain your texture and sound entries. Keep the final cartridge
beside its sidecars for automatic discovery, or use `--cart-c-debug` as shown.

In v32sim,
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
shared runtime code have no source location.

### Inspecting parameters and locals

`-g` reads source names and types for signed 32-bit, unsigned 32-bit, and
32-bit floating-point parameters from linked DWARF32 v4 with a usable line
table. If the location identifies an unmodified Wasm parameter for the whole
function, the compiler exposes its native frame slot after the prologue. Use
`--input-optimization=none` to preserve the input parameter indices for this
lookup.

With `-O0`, the compiler also follows source parameters and locals across
DWARF location-list ranges. A variable can move between Wasm parameter and
local slots. The compiler uses verified Wasm instruction offsets to select
its native frame slot. Gaps in a mapped code range display as
`<optimized out>`. An operand-stack location is one example of a gap.

The debugger respects nested blocks described by a single DWARF PC range
or a DWARF v4 range list. A local's locations are clipped to the enclosing
block's ranges. For recovered locals, the debugger shows the innermost
declaration once its location begins, even if its value is temporarily
unavailable. The enclosing declaration is visible between fragments and
after the block ends.

`-g` exposes named, unmodified `i32` and `f32` parameters from the Wasm name
section as a fallback. When backend passes are disabled with `-O0`, it also
exposes named Wasm scalar locals in their initialized frame slots. Assemble
with `v32as -g` and keep the `.vbin.vars` sidecar beside the ROM. Break inside
the function after its prologue and run `info locals` or `print NAME` in v32sim.

Use `-g -O0 -fscalar-allocation --input-optimization=none` to inspect Wasm
and DWARF locals with the scalar allocator enabled. The debugger shows a
register while the allocated value is live, `<optimized out>` when its
register can be reused, and a BP-relative location for locals that stay in
the frame. Call-clobber analysis, spill compaction, and linear-memory
forwarding can be enabled in this mode.

With `-g -O0 -floop-versioning`, the debugger follows loop counters and
Wasm byte pointers in the dedicated registers of the fast loop. It shows
their frame slots in the checked copy and after the loop writes back the
values. When both passes are enabled, the debugger uses the scalar
allocator's locations outside the fast loop. The other optimization passes
still need location tracking.

Named `i64` values and direct DWARF 64-bit integer locations are shown as
two unsigned words, `lo` and `hi`, when both words are adjacent in the
frame. Use `print NAME.lo` or `print NAME.hi` to inspect either word.
Register-allocated pairs still need additional location support.

Clang commonly uses the Wasm linear-memory stack for source variables at
`-O0`. The compiler can show a frame-relative variable in a straight-line
leaf function when the module never changes its Wasm stack pointer. It
translates the byte address to an absolute Vircon32 word address and
exposes the value only after its initializing store. This requires an
aligned 32-bit or 64-bit location. Dynamic frame addresses require support
in the debugger.

### Source paths from another build

Use `--debug-prefix-map FROM=TO` to rewrite the paths in assembly and IR
dump records. For example, if DWARF records
`/build/checkout/src/game.c` and your copy lives at
`/home/me/game/src/game.c`, use:

```sh
wasm2vircon -g --debug-prefix-map /build/checkout=/home/me/game game.wasm
```

Assemble the result with `v32as -g`. In v32sim, break on the source line and
run `list` after the breakpoint is hit to see the relocated source.
Use `--debug-prefix-map .=/home/me/game` for relative DWARF paths.
Repeat the option to map several source trees. The longest matching path
prefix wins, and the last option wins ties.

### Function names

With `-g`, a function uses its export name or retained Wasm name when it is
a unique debugger identifier. Missing, unsupported, or ambiguous names
use `wasm_function_INDEX`. With DWARF, use `break NAME` at the debugger
prompt. A stripped build still has named code symbols in the assembler's
`.vbin.sym` sidecar, which v32sim can use with `--expect-reach=NAME`.
`-g0` disables the records and is the default. The flag is independent of
optimization levels.
The official assembler accepts the annotated assembly. Debug names and
records leave the assembled program bytes identical.
