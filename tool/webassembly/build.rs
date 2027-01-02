use std::{env, fs, path::PathBuf, process::Command};

fn main() {
    let output = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let directory = |name| {
        println!("cargo:rerun-if-env-changed={name}");
        PathBuf::from(env::var_os(name).unwrap()).canonicalize().unwrap()
    };
    let project = directory("CARGO_MANIFEST_DIR");
    let store = directory("KVSPACE_SOURCE");
    let value = directory("KVLANG_XVALUE_SOURCE");
    let system = directory("WASI_SYSROOT");
    let document = project.join("../../rwkernel/browser/dom");
    let runtime = project.join("../../runtimec3");
    let mut sources = vec![
        runtime.join("src/vthread.c"),
        runtime.join("src/rwfunc.c"),
        runtime.join("rwkernellaunch/cpu/builtin.c"),
        runtime.join("rwkernellaunch/launch.c"),
        project.join("kvspace.c"),
        project.join("interpreter.c"),
        value.join("src/kvlangxvalue.c"),
    ];
    for name in
        ["kvspace_key", "kvspace_path_encoding", "kvspace_name_tree", "kvspace_xvalue_internal", "xvalue_head", "const"]
    {
        sources.push(store.join("src").join(format!("{name}.c")));
    }
    let mut files = fs::read_dir(&document)
        .unwrap()
        .map(|entry| entry.unwrap().path())
        .filter(|path| path.extension().is_some_and(|extension| extension == "c"))
        .collect::<Vec<_>>();
    files.sort();
    let mut declarations = String::from("&[");
    for path in files {
        let filename = path.file_name().unwrap();
        declarations.push_str(&format!("({filename:?}, include_str!({path:?})),"));
        sources.push(path);
    }
    declarations.push(']');
    fs::write(output.join("document.rs"), declarations).unwrap();
    assert!(Command::new("cmake")
        .current_dir(&output)
        .arg("-P")
        .arg(project.join("entries.cmake"))
        .status()
        .unwrap()
        .success());
    for directory in
        ["../../rwkernel", "../../runtimec3/rwkernellaunch", "../../kvlanglayout/include", "../../v9/include"]
    {
        println!("cargo:rerun-if-changed={directory}");
    }
    println!("cargo:rerun-if-changed=entries.cmake");
    println!("cargo:rerun-if-changed=interpreter.c");
    for source in ["src/vthread.c", "src/rwfunc.c", "src/vthread.h", "include/kvlang_runtime.h"] {
        println!("cargo:rerun-if-changed={}", runtime.join(source).display());
    }
    println!("cargo:rerun-if-changed=kvspace.c");
    println!("cargo:rerun-if-changed=kvspace_status.h");
    println!("cargo:rerun-if-changed=document.h");
    let mut compiler = Command::new("clang");
    compiler
        .current_dir(&output)
        .args([
            "--target=wasm32-wasip1",
            "-std=c11",
            "-Os",
            "-D_POSIX_C_SOURCE=200809L",
            "-D_WASI_EMULATED_GETPID",
            "-DRWKERNEL_CPU_ARCHITECTURE=\"cpu\"",
            "-matomics",
            "-mbulk-memory",
            "-mreference-types",
            "-ffunction-sections",
            "-fdata-sections",
            "-c",
            "--sysroot",
        ])
        .arg(&system)
        .arg("-include")
        .arg(project.join("kvspace_status.h"));
    for include in [
        &project,
        &output,
        &runtime.join("rwkernellaunch"),
        &project.join("../../kvlanglayout/include"),
        &project.join("../../v9/include"),
        &project.join("../../rwkernel"),
        &runtime.join("src"),
        &runtime.join("include"),
        &store.join("include"),
        &store.join("src"),
        &value.join("include"),
    ] {
        compiler.arg("-I").arg(include);
    }
    assert!(compiler.args(&sources).status().unwrap().success());
    for source in sources {
        let object = output.join(source.file_name().unwrap()).with_extension("o");
        println!("cargo:rustc-link-arg={}", object.display());
    }
    println!("cargo:rustc-link-arg={}/lib/wasm32-wasi/libwasi-emulated-getpid.a", system.display());
    println!("cargo:rustc-link-arg=-zstack-size=3145728");
}
