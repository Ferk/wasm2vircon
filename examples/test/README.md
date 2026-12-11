# Example benchmarks

This optional CTest project builds the selected examples and collects their
assembly instruction counts, program sizes, and function frame sizes. It is
separate from the main compiler build and test suite.

From the repository root, configure the benchmark project and run it with
verbose output:

```sh
cmake -S examples/test -B build/example-tests
ctest --test-dir build/example-tests -V
```

`-V` displays each language's live benchmark tour lines as cases finish. CTest's
usual non-verbose output only displays the test result unless it fails. The
examples can run different workloads or numbers of cases. Each checkpoint
identifies its workload and count. The ROM signals completion with the number
of results and a checksum. After preparing a case, the
ROM waits for the next display frame before starting its timer. Each case then
runs for at least 60 display frames, so setup cannot consume part of its
one-second measurement window.

The default selection includes C, C++, Zig, Rust, TinyGo, and AssemblyScript.
Each example requires its own language toolchain, `wasm2vircon`, and the official
`assemble` and `packrom` tools. A recent
`v32sim` and a Vircon32 BIOS enable the tour; Python 3 enables its live
per-case output. Without the simulator, its batch mode, or a BIOS, CTest still
collects static metrics. Without Python, it collects the aggregate simulator
profile without individual case lines. The simulator stops when the tour
finishes; the ROM itself returns to interactive mode.

The checkpoint protocol uses drawing point Y values `1200..1299` for results.
Subtract 1200, then divide by 10 for the workload ID (Boids 0, BunnyMark 1,
Alpha Swarm 2, Tilemap 3). The remainder carries the thousands digit of the
count, and drawing point X carries the rest. Completion uses Y = 1300 plus
the number of cases (up to 60), with the checksum in X. Clear Y before
publishing completion so the simulator watchpoint sees a new transition.
Saved Wasm needs to use this protocol to produce tour results.

Use CMake cache options when configuring to select other examples or tool
locations:

```sh
cmake -S examples/test -B build/example-tests \
  '-DBENCHMARK_EXAMPLES=c-boids;cpp-boids;zig-boids' \
  -DWASM2VIRCON_EXECUTABLE=/actual/path/to/wasm2vircon \
  -DV32SIM_EXECUTABLE=/actual/path/to/v32sim \
  -DV32SIM_BIOS=/actual/path/to/BiosWithoutLogo.v32
ctest --test-dir build/example-tests -V
```

Replace the example paths with files on your system. Each example's build
checks its own frontend dependencies. Set `BENCHMARK_REQUIRE_ALL=ON` to fail
when an example's required executable is missing, or set
`BENCHMARK_ENABLE_V32SIM=OFF` to collect static metrics only.

An existing build directory retains its previous `BENCHMARK_EXAMPLES` setting;
set it explicitly or use a fresh build directory to select the new default.

Results are written under `build/example-tests/results/`: `report.md` and
`summary.csv` contain the overview, `tour-results.csv` lists each language's
case results (when Python and v32sim are available), `frames.csv` lists function frame sizes,
`environment.txt` records tool identities, and `artifacts/` contains the
measured assembly, binary, ROM and simulator profile where available. The
collector replaces its `work/` and `artifacts/` subdirectories on each run.
Zig keeps its compiler caches under `cache/zig-boids/` in the output directory,
so repeat runs with the same output directory can reuse them.

You can also run the collector directly, without configuring CTest:

```sh
cmake -DEXAMPLES=c-boids -P examples/test/benchmark.cmake
```

That form writes to `build/optimization-baseline/` by default and accepts
`-DOUTPUT_DIR=...` to preserve multiple runs for comparison. Both forms use
the same runner and workload.

The collector saves `artifacts/<example>-frames.csv` alongside the address
profile and live case results. It includes per-frame CPU cycles, GPU activity,
and the reason each frame ended. Tours use `--fast`. Their watchpoints and
address profiling disable Turbo's polling-loop fast-forward, and Turbo skipped
no draws or cycles in the measured AssemblyScript tour.

In script mode the options are `EXAMPLES` and `ENABLE_V32SIM`; the
`BENCHMARK_EXAMPLES` and `BENCHMARK_ENABLE_V32SIM` names apply to the CTest
configuration above. CTest cache settings do not carry over to a separate
`cmake -P` invocation.

## Comparing backend passes

You can replay the collector's saved Wasm with a semicolon-separated list
of compiler arguments in `BACKEND_OPTIONS`. Keep the same Wasm, BIOS, and
simulator for each comparison.

```sh
cmake -DWASM_INPUT_DIR=build/optimization-baseline/inputs \
  '-DBACKEND_OPTIONS=-O2;-fframe-trimming;-fspill-compaction' \
  -DOUTPUT_DIR=build/compacted -P examples/test/benchmark.cmake
```

Compare program words and maximum per-function frame words in
`summary.csv`, and CPU usage and FPS for matching cases in
`tour-results.csv`. The collector records the selected options in
`environment.txt`. A zero-word reservation still counts as a function
frame when the BP prologue is present.

## Comparing input canonicalization

The collector now saves the exact measured Wasm modules in `inputs/`, named
`<example>.wasm`. Reuse those files to compare backend changes without rebuilding
frontends. `WASM_INPUT_DIR` selects this replay mode and disables frontend builds:

```sh
cmake -DWASM_INPUT_DIR=/absolute/path/to/baseline/inputs \
  -DINPUT_OPTIMIZATION=cse -DOPTIMIZATION_REMARKS=ON \
  -DWASM2VIRCON_EXECUTABLE=/absolute/path/to/wasm2vircon \
  -DOUTPUT_DIR=build/cse-comparison -P examples/test/benchmark.cmake
```

`INPUT_OPTIMIZATION` selects the compiler's opt-in pass profiles:

| Profile | Binaryen passes after removing unused module elements |
| --- | --- |
| `cleanup` (default) | `vacuum` |
| `locals` | `simplify-locals-nostructure`, `vacuum` |
| `loops` | `licm`, `vacuum` |
| `cse` | `local-cse`, `optimize-instructions`, `vacuum` |
| `none` | No normalization, including no export cleanup |

All profiles preserve the input memory image. Default cleanup retains its
existing conditional activation; opt-in profiles also run on simple modules.
Additional profiles may produce forms outside the restricted backend's supported
Wasm subset, so compare acceptance and correctness as well as speed and size.

To compare the four normalization profiles across all six saved frontends:

```sh
python3 examples/test/canonicalization.py \
  --translator /absolute/path/to/wasm2vircon \
  --input-dir /absolute/path/to/baseline/inputs \
  --output-dir build/canonicalization \
  --simulator /absolute/path/to/v32sim --bios /absolute/path/to/Bios.v32
```

Both collectors prefer the official assembler and fall back to v32as. To
choose an assembler explicitly, use `-DASSEMBLE_EXECUTABLE=/path/to/v32as`
with `benchmark.cmake` or `--assembler /path/to/v32as` with
`canonicalization.py`.

Omit both simulator arguments for static metrics only. `--jobs 4` runs four
independent fixed-clock collectors concurrently (the default is one). `--examples` and
`--profiles` select subsets. The script writes `comparison.csv`, `cases.csv`,
and `report.md`; each profile/example directory keeps collector logs, tool
hashes, source shape and loop remarks, original input hashes, assembly, and
simulator output. Unsupported transformations are reported as `rejected` and
remaining combinations continue; baseline failures and simulator failures make
the comparison command fail. Compare per-case CPU and FPS, since aggregate tour
instruction counts change with the number of completed updates.
