fn main() {
    let manifest = std::env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR");
    let lib = format!("{manifest}/../lib");
    let directory = format!("{manifest}/../rwkernel");
    println!("cargo:rerun-if-changed={directory}");
    let mut reserved = vec![
        "_branch".to_owned(),
        "_goto".to_owned(),
        "_return".to_owned(),
    ];
    for file in std::fs::read_dir(directory).unwrap() {
        let filename = file.unwrap().file_name().into_string().unwrap();
        if let Some(name) = filename
            .strip_suffix(".c")
            .filter(|name| name.starts_with('_'))
        {
            reserved.push(name.to_owned());
        }
    }
    reserved.sort();
    println!("cargo:rustc-env=KVLANG_ROOT_KERNELS={}", reserved.join(","));

    println!("cargo:rustc-link-search=native={lib}");
    println!("cargo:rustc-link-lib=dylib=kvspace");

    println!("cargo:rustc-link-lib=dylib=kvlang_xvalue");
    let origin = if cfg!(target_os = "macos") {
        "@loader_path"
    } else {
        "$ORIGIN"
    };
    println!("cargo:rustc-link-arg=-Wl,-rpath,{origin}/../../../lib");
    println!("cargo:rustc-link-arg=-Wl,-rpath,{origin}/../lib");
    if !cfg!(target_os = "macos") {
        println!("cargo:rustc-link-arg=-Wl,--disable-new-dtags");
    }
}
