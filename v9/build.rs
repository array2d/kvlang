fn main() {
    let manifest = std::env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR");
    let lib = format!("{manifest}/../lib");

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
