//! Cargo build driver for the freestanding Rust cartridge.
use std::env;
use std::ffi::OsString;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};

const PROJECT_NAME: &str = "RustBoids";
const WASM_NAME: &str = "rust-boids.wasm";
const ENTRY: &str = "vircon_main";

fn run(command: &mut Command) -> Result<(), String> {
    let display = format!("{command:?}");
    let status = command
        .status()
        .map_err(|error| format!("cannot run {display}: {error}"))?;
    if !status.success() {
        return Err(format!("{display} failed with {status}"));
    }
    Ok(())
}

fn executable(variable: &str, default: &str) -> OsString {
    env::var_os(variable)
        .filter(|value| !value.is_empty())
        .unwrap_or_else(|| default.into())
}

fn build() -> Result<(), String> {
    let mut wasm_only = false;
    for arg in env::args().skip(1) {
        match arg.as_str() {
            "--wasm-only" => wasm_only = true,
            "--help" | "-h" => {
                println!(
                    "cargo v32 [--wasm-only]\n\nBuild the Vircon32 ROM, or only its Wasm input."
                );
                return Ok(());
            }
            _ => return Err(format!("unknown argument: {arg}")),
        }
    }

    let root = Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .ok_or("missing project directory")?;
    let output = match env::var_os("CARGO_TARGET_DIR").filter(|value| !value.is_empty()) {
        Some(path) => {
            let path = PathBuf::from(path);
            if path.is_absolute() {
                path
            } else {
                env::current_dir().map_err(|e| e.to_string())?.join(path)
            }
        }
        None => root.join("target"),
    };
    fs::create_dir_all(&output)
        .map_err(|error| format!("cannot create {}: {error}", output.display()))?;

    // Preserve user-provided RUSTFLAGS while exporting the cartridge entry.
    let mut rustflags = env::var_os("RUSTFLAGS").unwrap_or_default();
    rustflags.push(format!(" -C link-arg=--export={ENTRY}"));
    run(Command::new(executable("CARGO", "cargo"))
        .current_dir(root)
        .env("CARGO_TARGET_DIR", &output)
        .env("RUSTFLAGS", rustflags)
        .args(["build", "--release", "--target", "wasm32-unknown-unknown"]))?;
    let wasm = output
        .join("wasm32-unknown-unknown/release")
        .join(WASM_NAME);
    if wasm_only {
        println!("Built {}", wasm.display());
        return Ok(());
    }

    let asm = output.join(format!("{PROJECT_NAME}.asm"));
    let binary = output.join(format!("{PROJECT_NAME}.vbin"));
    let xml = output.join(format!("{PROJECT_NAME}.rom.xml"));
    let rom = output.join(format!("{PROJECT_NAME}.v32"));
    run(
        Command::new(executable("WASM2VIRCON_EXECUTABLE", "wasm2vircon"))
            .arg(&wasm)
            .args(["--entry", ENTRY, "-o"])
            .arg(&asm),
    )?;
    run(Command::new(executable("ASSEMBLE_EXECUTABLE", "assemble"))
        .arg("-o")
        .arg(&binary)
        .arg(&asm))?;
    fs::write(&xml, format!("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<rom-definition version=\"1.0\">\n  <rom type=\"cartridge\" title=\"Rust Boids\" version=\"1.0\" />\n  <binary path=\"{PROJECT_NAME}.vbin\" />\n  <textures />\n  <sounds />\n</rom-definition>\n"))
        .map_err(|error| format!("cannot write {}: {error}", xml.display()))?;
    run(Command::new(executable("PACKROM_EXECUTABLE", "packrom"))
        .arg("-o")
        .arg(&rom)
        .arg(&xml))?;
    println!("Built {}", rom.display());
    Ok(())
}

fn main() -> ExitCode {
    match build() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("cargo v32: {error}");
            ExitCode::FAILURE
        }
    }
}
