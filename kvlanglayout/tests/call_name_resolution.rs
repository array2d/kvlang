
use kvlanglayout::{compile, init_dirs, Kv};

struct TempStore(String);

impl Drop for TempStore {
    fn drop(&mut self) {
        kvlanglayout::ffi::remove_test_store(&self.0);
    }
}

fn fresh_kv(tag: &str) -> (TempStore, Kv) {
    let dsn = kvlanglayout::ffi::test_dsn(&format!("callname_{tag}"));
    let store = TempStore(dsn.clone());
    kvlanglayout::ffi::remove_test_store(&dsn);

    let mut kv = Kv::conn(&dsn);
    init_dirs(&mut kv).unwrap();
    (store, kv)
}

#[test]
fn same_package_bare_call_is_rejected() {
    let (_store, mut kv) = fresh_kv("bare");
    let err = compile(
        &mut kv,
        "lib p/ {\n    def helper_int(*int64 #x) -> (*int64 #r) { *r = *x }\n    def caller() -> (*int64 #r) { helper_int(1) -> (*r) }\n}\n",
    )
    .unwrap_err();
    assert!(err.contains("未定义函数 helper_int"), "{err}");
    assert!(err.contains("未给出被调函数的完整路径"), "{err}");
}

#[test]
fn same_package_qualified_call_is_accepted() {
    let (_store, mut kv) = fresh_kv("qual");
    compile(
        &mut kv,
        "lib p/ {\n    def helper_int(*int64 #x) -> (*int64 #r) { *r = *x }\n    def caller() -> (*int64 #r) { p/helper_int(1) -> (*r) }\n}\n",
    )
    .unwrap();
}

#[test]
fn global_bare_call_is_accepted() {
    let (_store, mut kv) = fresh_kv("global");
    compile(
        &mut kv,
        "def helper_int(*int64 #x) -> (*int64 #r) { *r = *x }\ndef caller() -> (*int64 #r) { helper_int(1) -> (*r) }\n",
    )
    .unwrap();
}

#[test]
fn calls_use_names_without_the_storage_prefix() {
    let (_store, mut library) = fresh_kv("absolute");
    for name in ["/lib/p/helper", "/lib/helper", "/lib/p/_helper", "/lib/_helper"] {
        let source = format!("def caller() -> () {{ {name}() -> () }}\n");
        assert!(kvlanglayout::vet(&source).unwrap_err().contains("去掉 /lib/"));
        assert!(compile(&mut library, &source).unwrap_err().contains("去掉 /lib/"));
    }
}

#[test]
fn global_wins_over_same_package_function() {
    let (_store, mut kv) = fresh_kv("shadow");
    compile(
        &mut kv,
        "def f(*int64 #x) -> (*int64 #r) { *r = *x }\nlib p/ {\n    def f(*int64 #x) -> (*int64 #r) { *r = *x }\n    def caller() -> (*int64 #r) { f(1) -> (*r) }\n}\n",
    )
    .unwrap();
}

#[test]
fn unknown_bare_call_is_rejected() {
    let (_store, mut kv) = fresh_kv("unknown");
    let err = compile(&mut kv, "def t() -> () {\n    debugger() -> ()\n}\n").unwrap_err();
    assert!(err.contains("未定义函数 debugger"), "{err}");
    assert!(err.contains("未给出被调函数的完整路径"), "{err}");
}

#[test]
fn architecture_applies_to_definitions_only() {
    let signature = "def _fill() -> ()";
    for suffix in ["", " on cpu"] {
        let decl = kvlanglayout::parser::parse_rwkernel_declaration(&format!("{signature}{suffix}")).unwrap();
        assert_eq!(decl.architecture, "cpu");
    }
    for path in [
        "", "/gpu", "gpu/", "cpu//arm", "gpu/../nvidia", "gpu/nvidia/.", "GPU",
        "gpu/nvidia/turing/sm_75", "gpu/nvidia/sm_", "gpu/nvidia/sm_75/extra", "gpu/nvidia/sm_7x",
        "gpu/nvidia/Hopper", "cuda", "gpu/nvidia on gpu", "gpu/nvidia/cuda", "gpu/nvidia/rust", "gpu/nvidia/c",
    ] {
        let source = format!("{signature} on {path}");
        assert!(kvlanglayout::parser::parse_rwkernel_declaration(&source).is_err(), "{source}");
        assert!(kvlanglayout::vet(&format!("def f() -> () on {path} {{}}")).is_err(), "{path}");
    }
    for invalid in [
        "def f() -> () { _fill() on gpu }",
        "def f() -> () { value:int64 = _fill() on gpu }",
        "def f() -> () { _fill() -> (value:int64 on gpu) }",
    ] {
        assert!(kvlanglayout::vet(invalid).is_err(), "{invalid}");
    }
}

#[test]
fn architecture_is_an_execution_requirement_and_not_a_published_artifact() {
    let (_store, mut library) = fresh_kv("architecture");
    for architecture in ["", "gpu/nvidia/sm_75", "cpu/arm/aarch64", "cpu", "gpu", ""] {
        let suffix = if architecture.is_empty() { String::new() } else { format!(" on {architecture}") };
        let source = format!("lib math/ {{ def square(*float32 #x) -> (*float32 #y){suffix} {{ *y = *x × *x }} }}");
        compile(&mut library, &source).unwrap();
        let formatted = kvlanglayout::format(&source).unwrap();
        let reconstructed = kvlanglayout::printlib(&mut library, "/lib/math/square");
        let target = library.get_one("/lib/math/square/.target");
        let original = library.get_one("/lib/math/square/.src");
        assert!(std::str::from_utf8(kvlanglayout::kvkind::body(&original)).unwrap().contains(&format!("{suffix} {{ *y")));
        assert!(library.get_one("/lib/math/_square/.isa").is_empty());
        assert!(library.get_one("/lib/math/square/.isa").is_empty());
        if matches!(architecture, "" | "cpu") {
            assert!(target.is_empty());
            assert!(!formatted.contains(" on "));
            assert!(!reconstructed.contains(" on "));
        } else {
            assert_eq!(kvlanglayout::kvkind::body(&target), architecture.as_bytes());
            assert!(formatted.contains(&suffix));
            assert!(reconstructed.contains(&suffix));
        }
    }
}
