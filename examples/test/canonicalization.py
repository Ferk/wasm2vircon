#!/usr/bin/env python3
"""Compare opt-in input passes using identical saved Wasm and the shared collector."""

import argparse
import csv
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys

EXAMPLES = ("c-boids", "cpp-boids", "zig-boids", "rust-boids", "tinygo-boids", "as-boids")
PROFILES = ("cleanup", "locals", "loops", "cse")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--translator", required=True, type=Path)
    parser.add_argument("--assembler", type=Path, help="override assembler discovery")
    parser.add_argument("--input-dir", required=True, type=Path,
                        help="collector inputs/ directory containing <example>.wasm")
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--profiles", nargs="+", choices=PROFILES, default=PROFILES)
    parser.add_argument("--examples", nargs="+", choices=EXAMPLES, default=EXAMPLES)
    parser.add_argument("--simulator", type=Path)
    parser.add_argument("--bios", type=Path)
    parser.add_argument("--jobs", type=int, default=1, help="independent fixed-clock collector processes")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if bool(args.simulator) != bool(args.bios):
        parser.error("--simulator and --bios must be supplied together")
    cmake = shutil.which("cmake")
    if cmake is None:
        parser.error("cmake was not found")
    translator, inputs, output = args.translator.resolve(), args.input_dir.resolve(), args.output_dir.resolve()
    if not translator.is_file():
        parser.error(f"translator does not exist: {translator}")
    assembler = args.assembler.resolve() if args.assembler else None
    if assembler is not None and not assembler.is_file():
        parser.error(f"assembler does not exist: {assembler}")
    for example in args.examples:
        if not (inputs / f"{example}.wasm").is_file():
            parser.error(f"missing input: {inputs / (example + '.wasm')}")
    output.mkdir(parents=True, exist_ok=True)
    collector = Path(__file__).with_name("benchmark.cmake").resolve()
    def collect(pair):
        profile, example = pair
        result_cases = []
        destination = output / profile / example
        destination.mkdir(parents=True, exist_ok=True)
        command = [cmake, f"-DEXAMPLES={example}", f"-DWASM_INPUT_DIR={inputs}",
                   f"-DOUTPUT_DIR={destination}", f"-DWASM2VIRCON_EXECUTABLE={translator}",
                   f"-DINPUT_OPTIMIZATION={profile}", "-DOPTIMIZATION_REMARKS=ON", "-DREQUIRE_ALL=ON",
                   f"-DENABLE_V32SIM={'ON' if args.simulator else 'OFF'}"]
        if args.simulator:
            command += [f"-DV32SIM_EXECUTABLE={args.simulator.resolve()}",
                        f"-DV32SIM_BIOS={args.bios.resolve()}"]
        if assembler is not None:
            command.append(f"-DASSEMBLE_EXECUTABLE={assembler}")
        command += ["-P", str(collector)]
        try:
            result = subprocess.run(command, capture_output=True, text=True, timeout=240)
            log = result.stdout + result.stderr
            status = "ok" if result.returncode == 0 else (
                "rejected" if "wasm2vircon translation failed" in log else "failed")
        except subprocess.TimeoutExpired as error:
            status, log = "failed", f"Collector timed out: {error}"
        (destination / "collector.log").write_text(log, encoding="utf-8")
        row = {"profile": profile, "example": example, "status": status,
               "program_words": "", "instruction_count": "", "wasm_sha256": ""}
        if status == "ok":
            with (destination / "summary.csv").open(newline="", encoding="utf-8") as stream:
                summary = next(csv.DictReader(stream))
            expected = hashlib.sha256((inputs / f"{example}.wasm").read_bytes()).hexdigest()
            if summary["wasm_sha256"] != expected:
                raise RuntimeError(f"collector changed the input for {profile}/{example}")
            for field in ("program_words", "instruction_count", "wasm_sha256"):
                row[field] = summary[field]
            with (destination / "tour-results.csv").open(newline="", encoding="utf-8") as stream:
                for case in csv.DictReader(stream):
                    result_cases.append({"profile": profile, **case})
        print(f"{profile:8} {example:14} {status:8} words={row['program_words'] or '-'}", flush=True)
        return row, result_cases

    pairs = [(profile, example) for profile in args.profiles for example in args.examples]
    rows, cases = [], []
    failed = False
    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        for row, result_cases in executor.map(collect, pairs):
            rows.append(row)
            cases.extend(result_cases)
            failed |= row["status"] == "failed" or (row["profile"] == "cleanup" and row["status"] != "ok")
    with (output / "comparison.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=("profile", "example", "status", "program_words",
                                                  "instruction_count", "wasm_sha256"))
        writer.writeheader()
        writer.writerows(rows)
    with (output / "cases.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=("profile", "example", "case", "count", "fps",
                                                  "gpu_percent", "cpu_percent"))
        writer.writeheader()
        writer.writerows(cases)
    lines = ["# Input canonicalization comparison", "",
             "Every profile uses identical saved Wasm per example. Per-run environment metadata, assembly,",
             "shape/loop remarks and simulator results are retained in each profile/example directory.", "",
             "| Profile | Example | Status | Program words | BunnyMark 2500 CPU | FPS |",
             "| --- | --- | --- | ---: | ---: | ---: |"]
    for row in rows:
        case = next((case for case in cases if case["profile"] == row["profile"] and
                     case["example"] == row["example"] and case["case"] == "BunnyMark" and
                     case["count"] == "2500"), {})
        lines.append(f"| {row['profile']} | {row['example']} | {row['status']} | {row['program_words'] or '-'} | "
                     f"{case.get('cpu_percent', '-')} | {case.get('fps', '-')} |")
    (output / "report.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"canonicalization: {error}", file=sys.stderr)
        sys.exit(1)
