mod compiler;
mod expression;
mod intrinsics;

use kvlanglayout::{ffi, kvkind, Kv};
use std::process::ExitCode;

const MATERIAL: &str = "/lib/graphics/Material/";

fn compile(library: &mut Kv, vertex: &str, fragment: &str, destination: &str) -> Result<(), String> {
    let path =
        destination.strip_prefix("--write=/").and_then(|s| s.strip_suffix('/')).ok_or("expected --write=/material/")?;
    if path.split('/').any(str::is_empty) || matches!(path.split('/').next(), Some("lib" | "vthread")) {
        return Err(format!("invalid material group /{path}/"));
    }
    let group = format!("/{path}/");
    if library.langtype_of(MATERIAL) != kvkind::KIND_DEF_STRUCT
        || ["vertex", "fragment"].iter().any(|key| library.langtype_of(&format!("{MATERIAL}{key}")) != "[]uint8")
    {
        return Err("load stdlib/graphics/material.kv before compiling".into());
    }
    let current = library.get_one(&group);
    if !current.is_empty() && ffi::wire_langtype(&current).as_deref() != Some(MATERIAL) {
        return Err(format!("{group} is not a graphics/Material/"));
    }
    let sources = compiler::program(library, vertex, fragment)?;
    for (field, source) in ["vertex", "fragment"].iter().zip(sources) {
        ffi::xvalue_to_wire(library, &format!("{group}{field}"), "[]uint8", source.as_bytes())?;
    }
    ffi::xvalue_to_wire(library, &group, MATERIAL, &[])
}

fn run(arguments: &[String]) -> Result<(), String> {
    match arguments {
        [action, store] if action == "register" => intrinsics::register(&mut Kv::try_conn(store)?),
        [action, store, vertex, fragment, destination] if action == "compile" =>
            compile(&mut Kv::try_conn(store)?, vertex, fragment, destination),
        _ => Err("usage: rwkernelglsl register STORE\n       rwkernelglsl compile STORE /lib/VERTEX /lib/FRAGMENT --write=/material/".into()),
    }
}

fn main() -> ExitCode {
    match run(&std::env::args().skip(1).collect::<Vec<_>>()) {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("rwkernelglsl: {message}");
            ExitCode::FAILURE
        }
    }
}
