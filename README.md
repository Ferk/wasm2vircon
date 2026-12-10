# wasm2vircon

`wasm2vircon` is a restricted WebAssembly-to-[Vircon32](https://www.vircon32.com/)
compiler path for freestanding wasm32 programs.

```text
C source → clang wasm32 → wasm2vircon → Vircon32 assembly → .v32 ROM
```

It is designed to reuse Clang, [Binaryen](https://github.com/WebAssembly/binaryen),
and the official [Vircon32 resource, assembler, and ROM-packaging tools](https://github.com/vircon32/ComputerSoftware).
It is not a general WebAssembly runtime, a C standard library, or a replacement
for the official assembler.

`include/vircon.h` is the complete, documented public C API and is header-only:
applications need only include it. See [the C API reference document](docs/v32-c-api.md) for more details.

For an introduction to the restricted Wasm input profile, including the exact
supported instructions and deliberately unsupported WebAssembly features, see [the
Vircon32 WASM reference document](docs/v32-wasm-reference.md).

## Using `wasm2vircon` to build ROMs

Install or otherwise place a compatible `wasm2vircon` executable on `PATH`.
The rest of the requirements depend on the source-language frontend and the
build driver used by the cartridge:

- a compiler/toolchain that emits a compatible freestanding Wasm module—for
  example Clang plus `wasm-ld` for C/C++, TinyGo, Zig, Rust, or AssemblyScript;
- `assemble` or `v32as` for assembly, and the official `packrom` tool,
  regardless of source language;
- `png2vircon` and `wav2vircon` only when the cartridge uses PNG textures or
  WAV sounds; and
- the build driver chosen by the project, such as CMake, Cargo, Zig's build
  system, Make, or another equivalent tool.

Each supplied example names its exact frontend and build-driver requirements
in its own README. The C/C++ and TinyGo examples use CMake, the Zig example
uses `zig build`, the Rust example uses `cargo v32`, and the
[AssemblyScript example](examples/as-boids) uses `npm run build`.

For a linked Wasm module, the debug cartridge recipe runs wasm2vircon,
v32as, and packrom and keeps the v32sim sidecars beside the cartridge.
See the [debugger workflow](docs/dwarf.md#debugging-in-v32sim).

To build the benchmark ROMs and collect optional v32sim measurements, run `cmake -P examples/test/benchmark.cmake`.
See the [benchmark test README](examples/test/README.md) for requirements,
output files, and options.

C++ projects that use the standard library additionally need a Wasm-targeting
Clang/libc++ SDK such as wasi-sdk. Native host libc++/libstdc++ headers are not
a compatible substitute. The currently verified freestanding subset includes
official libc++ `std::vector` with exceptions and RTTI disabled; see the C API
reference and the C++ BunnyMark example for the exact profile.

You do **not** need Binaryen headers, `libbinaryen`, or an external `wasm-opt`
program merely to use a prebuilt compiler. A dynamically linked prebuilt
binary can additionally require the Binaryen shared library supplied with that
binary or installed by its package; a statically linked binary does not.

## Inspecting a Wasm module

Use validation without generating assembly when checking whether a module fits
the current restricted profile:

```sh
wasm2vircon --validate-only build/game.wasm --entry main
```

For a module that is not yet accepted, use the raw Binaryen inventory report:

```sh
wasm2vircon --report-profile build/game.wasm > build/game.profile.txt
```

The report lists module counts, imports, defined-function signatures and local
counts, input DWARF sections and best-available function source locations,
followed by Binaryen's complete Wasm text. It deliberately does not claim that
the module is VirconWasm-compatible; use `--validate-only` for that answer.
Unstripped frontend Wasm is accepted even when the installed Binaryen cannot
decode its DWARF directly. See [WebAssembly DWARF input](docs/dwarf.md) for the
supported line-table forms and current debugger-mapping limitations.

For source breakpoints, stepping, and backtraces in v32sim, compile with
`-g` and assemble with `v32as -g`. Debug records are opt-in and work at every
backend optimization level. See the [debugger workflow](docs/dwarf.md#debugging-in-v32sim).

To inspect lowering decisions while generating a cartridge's assembly:

```sh
wasm2vircon build/game.wasm --optimization-remarks -o build/game.asm 2> build/optimization.log
```

Remarks describe accepted and rejected loops, native word pointers, promoted
loop locals, independent store guards, direct condition rewrites and proven
safe float conversions. They go to stderr and do not change assembly. An
accepted loop still has runtime guards and can execute its checked fallback.

The default input pass profile remains `cleanup`. Opt-in evaluation profiles
are available as `--input-optimization=locals`, `loops`, or `cse`; they run
selected Binaryen passes before restricted-profile validation. A transformed
module can therefore be rejected if it introduces an unsupported Wasm form.
`--input-optimization=none` is equivalent to `--skip-input-optimization`; these
two flags cannot be combined. See the [canonicalization comparison workflow](examples/test/README.md#comparing-input-canonicalization)
for pass lists and reproducible measurements on saved Wasm inputs.

## Build wasm2vircon from source

### Prerequisites

To compile the `wasm2vircon` executable itself, install only:

- CMake and a C compiler;
- Binaryen development files (`binaryen-c.h` and `libbinaryen`).

Clang, `wasm-ld`, and the Vircon32 command-line tools are needed later to
build ROMs or run the complete integration tests, not to compile the compiler
binary itself.

CMake first tries `find_package(Binaryen CONFIG)` and consumes an exported
Binaryen target when one is installed. This is the preferred route because the
package supplies Binaryen's include paths and static-library dependencies.
Legacy installations that provide only `binaryen-c.h` and a `binaryen` library
continue to work through a header/library fallback. Set `Binaryen_ROOT` or
`CMAKE_PREFIX_PATH` to point CMake at a nonstandard package installation.

### Building

The project invokes the official Vircon32 command-line tools from `PATH`; it
does not use the source copies in `reference/` as build dependencies.

```sh
cmake -S . -B build
cmake --build build
```

This creates `build/wasm2vircon`. Confirm the command-line interface with:

```sh
build/wasm2vircon --help
```

### Installing

CMake installs the executable, a generated section-1 manual, and the README,
license and reference documents. For a user-local install:

```sh
cmake --install build --prefix "$HOME/.local"
export PATH="$HOME/.local/bin:$PATH"
wasm2vircon --version
man wasm2vircon
```

Keep the PATH setting in your shell configuration if that directory is not
already included. A system install uses CMake's default prefix (`/usr/local`
on Unix) and may require privileges. `cmake --build build --target install`
uses the prefix configured with `-DCMAKE_INSTALL_PREFIX=/your/prefix`.
The standard `CMAKE_INSTALL_BINDIR`, `CMAKE_INSTALL_MANDIR` and
`CMAKE_INSTALL_DOCDIR` settings customize destinations; `DESTDIR` supports
staged packaging on Unix. The build does not modify PATH or install Binaryen's
shared library; a dynamic build needs that dependency available at runtime.

The manual is generated from [its source template](man/wasm2vircon.1.in) during
configuration, using the same project version as `--version`. No manpage
generator or formatter is required to build or install it. Before installing,
view it with `man -l build/man/wasm2vircon.1`; the `manpage` build target is
also available.

### Command-line interface

`wasm2vircon --help` groups every option and includes examples. Existing
commands using `--entry NAME` and `-o FILE` remain supported. Translation
without `-o` writes beside the input, replacing its extension with `.asm`:

```sh
wasm2vircon game.wasm
wasm2vircon game.wasm -e vircon_main --output game.asm
wasm2vircon --validate-only game.wasm --entry=vircon_main
wasm2vircon game.wasm --input-optimization cleanup --optimization-remarks
```

Use `-v` or `--verbose` to see the selected entry, input optimization profile,
backend passes and output path on stderr. `--stats` adds a human-readable
translation summary on stderr. Use `--stats=json` for one JSON object on
stdout, with diagnostics and optimization remarks on stderr.

```sh
wasm2vircon game.wasm --verbose --stats
wasm2vircon game.wasm --stats=json > compile-stats.json
```

Statistics are reported after successful translation. Instruction counts are
static and exclude labels and data. Assembly size is measured in text file
bytes. Stage timings measure host CPU time in milliseconds.

Use `-O0` to skip the optional backend passes, `-O1` for local
simplification, or `-O2` for the default pipeline. These levels control the
passes listed by `--list-passes`. Input normalization and instruction
selection have their own rules, and validation and trap semantics apply at
every level. Use `--input-optimization` to select the Binaryen profile.

```sh
wasm2vircon --list-passes -O1
wasm2vircon game.wasm -O2 -fno-loop-versioning --stats
```

An explicit `-fPASS` or `-fno-PASS` takes precedence over the preset
regardless of order. When a switch is repeated for the same pass, the last
setting wins. The last `-O` flag selects the preset.

These opt-in backend switches can be used to compare output:

```sh
wasm2vircon game.wasm -O2 -fconstant-propagation -fdead-register-writes --stats
```

`constant-propagation` tracks integer register values across control-flow
joins and folds proven branches and arithmetic. `dead-register-writes`
removes unused register moves after allocation and final local cleanup.
The statistics report transformations from both passes.

`-fframe-trimming` reserves stack space for the temporary slots lowering
actually uses. It retains the frame pointer for incoming arguments and
debugger backtraces. `-fcall-clobbers` gives scalar allocation register
usage from proven direct callees, including transitive calls. Use it with
`-O2` or `-fscalar-allocation`. Recursive edges and unresolved callees use
the conservative calling convention.

`-fspill-compaction` packs surviving temporary slots after register
allocation and cleanup. It preserves local offsets, outgoing arguments,
and the BP frame chain. Compaction skips frames with unclassified stack
accesses. Both frame-sizing passes retain the original layout for modules
that import native RAM reads.
`--stats` reports the sum of frame words reclaimed across the module.

To inspect an intermediate stage, choose a new dump filename and a stage
from `--list-passes`.

```sh
wasm2vircon game.wasm --check-ir --dump-ir=game.lowered.ir --dump-after=lowering
```

`--dump-ir=FILE` defaults to the final IR. The snapshot uses assembly
notation with annotations for linear-memory operands and bulk frame zeroing.
Existing files are protected. A skipped pass gives a snapshot of the IR at
the point where that pass would have run. `--check-ir` reports structural
errors with the stage and node index.

CMake looks for `assemble` first and falls back to `v32as`. Set
`VIRCON_ASSEMBLE_EXECUTABLE` for the compiler test suite or
`ASSEMBLE_EXECUTABLE` for CMake examples and the benchmark collector to
choose a specific executable. The Rust and AssemblyScript examples accept
`ASSEMBLE_EXECUTABLE` in the environment. The Zig example accepts
`zig build -Dassembler=v32as`.

Long options taking values also accept `--option=value`; `--` ends option
parsing for filenames beginning with a hyphen. `-h` and `-V` are aliases for
`--help` and `--version`. Inspection modes write to stdout and do not produce
assembly. Exit status is 0 for success, 1 for compilation or file errors, and
2 for invalid usage. See `man wasm2vircon` for the complete option reference.

### Windows with MSYS2

Open the **MSYS2 UCRT64** terminal and install the matching native toolchain,
CMake, Ninja, and Binaryen. Run the configure and build commands in that same
terminal, from the project directory:

```sh
pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-binaryen
/ucrt64/bin/cmake -S . -B build-ucrt64 -G Ninja \
  -DCMAKE_MAKE_PROGRAM="$(cygpath -m /ucrt64/bin/ninja.exe)" \
  -DCMAKE_C_COMPILER="$(cygpath -m /ucrt64/bin/gcc.exe)"
/ucrt64/bin/cmake --build build-ucrt64
./build-ucrt64/wasm2vircon.exe --help
```

To install into the active UCRT64 prefix, run
`/ucrt64/bin/cmake --install build-ucrt64 --prefix "$(cygpath -m /ucrt64)"`.
Its `bin` directory is already on PATH in that terminal. You can instead choose
a user-owned prefix and add its `bin` directory to PATH.

If CMake reports that it cannot find Ninja, check the terminal and installation:

```sh
echo "$MSYSTEM"                 # should print UCRT64
command -v cmake ninja gcc      # should find the tools in /ucrt64/bin
pacman -Q mingw-w64-ucrt-x86_64-ninja
ls -l /ucrt64/bin/ninja.exe
```

If `MSYSTEM` is not `UCRT64`, open the **MSYS2 UCRT64** shortcut and retry.
If the package or executable is missing, rerun the `pacman -S` command above
in that terminal. The explicit `CMAKE_MAKE_PROGRAM` path avoids relying on
CMake finding Ninja on `PATH`. If a previous configuration cached a different
generator or tool path, configure with a new build directory name (or remove
the old build directory after checking that it contains no files you need).
An IDE that invokes CMake separately needs the same UCRT64 environment or its
own configuration pointing to these tools.

Use the same MSYS2 environment for the compiler and Binaryen; other MinGW
environments require their corresponding packages. CMake searches the active
MinGW compiler's prefix for Binaryen. If using a different installation, set
`-DBinaryen_ROOT=C:/path/to/prefix` (the directory containing `include` and
`lib`). Start with a fresh build directory after changing toolchains or paths.
MSYS2's Binaryen package provides a DLL and import library, so keep the matching
MSYS2 `bin` directory on `PATH` when running the executable. Its other runtime
DLL dependencies must also be available when distributing the executable.

## Testing

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Tests are opt-in: a normal CMake configuration builds only `wasm2vircon` and
does not discover or build the native test helpers. Enabling `BUILD_TESTING`
builds focused compiler tests and project-owned compatibility ports through the
complete ROM pipeline. Optional v32sim execution tests are supplemental to
manual desktop-emulator graphics and audio checks.

### Binaryen cleanup and linkage

Binaryen is required to decode Wasm, so wasm2vircon always runs its narrow
in-process cleanup before compiler-owned linker-artifact legalization. The
cleanup runs only `remove-unused-module-elements` and `vacuum`; it neither runs
`-O2` nor exposes Binaryen objects beyond the Wasm frontend boundary.

`WASM2VIRCON_EMBEDDED_BINARYEN` controls Binaryen linkage, not cleanup:

```sh
cmake -S . -B build -DWASM2VIRCON_EMBEDDED_BINARYEN=ON
cmake --build build
```

`AUTO` prefers static Binaryen when available, `ON` requires static linkage,
and `OFF` requires dynamic linkage. Static linkage may need a C++ runtime such
as `libstdc++` or `libc++`; wasm2vircon's own sources remain C. Neither
ordinary builds nor tests require an external `wasm-opt`.

`--skip-input-optimization` is retained as an explicit diagnostic/test mode.
It bypasses only the two Binaryen passes for that invocation; Binaryen decoding,
compiler-owned legalization, validation, lowering, and emission still run.

### Compiler-owned raw-linker legalization

After Binaryen cleanup, wasm2vircon performs a small conservative legalization
pass. It removes
unreferenced globals and unobserved table/element scaffolding, and accepts an
`i32`-typed loop only when its direct fallthrough tail is an unconditional
branch back to the same loop. This covers common raw `wasm-ld` frame-loop
shapes without implementing general Wasm optimization. Referenced globals,
exported globals/tables, mutable table operations, ordinary
value-producing loops, and unused defined functions remain outside this cleanup
and are still validated normally.

## Supported frontend contract

The build helper deliberately uses:

```text
--target=wasm32-unknown-unknown -O2
-ffreestanding -fno-builtin -nostdlib
wasm-ld --no-entry --export=main --allow-undefined
```

Raw linked Wasm is accepted through compiler-owned linker-artifact
legalization. Do not feed arbitrary Wasm modules to the compiler and expect
them to work.

The compiler accepts defined scalar `i32` and `f32` Wasm globals with constant
initializers. Immutable globals lower to immediate values. Mutable globals
occupy one compiler-owned Vircon32 RAM word each, starting at word 999997 and
descending; startup initializes them before calling the entry function. This
storage is separate from Wasm linear memory, so a `global.get` value is not a
pointer to the global's physical word. The canonical `__stack_pointer` keeps
its dedicated compiler control word. Imported globals, other value types, and
nonconstant initializers remain unsupported.

A Wasm export of an immutable address global remains visible in
`--report-profile` as module metadata. The generated ROM does not expose Wasm
exports to the host; an exported byte address still refers to Wasm linear
memory and must be interpreted using the documented byte-to-word mapping.

Write the program entry point as `void main(void)`, matching the official
Vircon C convention. The example exports `main`; adapt its `wasm-ld --export`
and `wasm2vircon --entry` arguments for other frontend conventions such as an
explicitly exported Zig C-ABI function.
