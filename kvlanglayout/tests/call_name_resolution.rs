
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
        "lib p/ {\n    def helper_int(*int64 #x) -> (*int64 #r) { *x -> *r }\n    def caller() -> (*int64 #r) { helper_int(1) -> *r }\n}\n",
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
        "lib p/ {\n    def helper_int(*int64 #x) -> (*int64 #r) { *x -> *r }\n    def caller() -> (*int64 #r) { p/helper_int(1) -> *r }\n}\n",
    )
    .unwrap();
}

#[test]
fn global_bare_call_is_accepted() {
    let (_store, mut kv) = fresh_kv("global");
    compile(
        &mut kv,
        "def helper_int(*int64 #x) -> (*int64 #r) { *x -> *r }\ndef caller() -> (*int64 #r) { helper_int(1) -> *r }\n",
    )
    .unwrap();
}

#[test]
fn calls_use_names_without_the_storage_prefix() {
    let (_store, mut library) = fresh_kv("absolute");
    for name in ["/lib/p/helper", "/lib/helper", "/lib/p/_helper", "/lib/_helper"] {
        let source = format!("def caller() -> () {{ {name}() }}\n");
        assert!(kvlanglayout::vet(&source).unwrap_err().contains("去掉 /lib/"));
        assert!(compile(&mut library, &source).unwrap_err().contains("去掉 /lib/"));
    }
}

#[test]
fn global_wins_over_same_package_function() {
    let (_store, mut kv) = fresh_kv("shadow");
    compile(
        &mut kv,
        "def f(*int64 #x) -> (*int64 #r) { *x -> *r }\nlib p/ {\n    def f(*int64 #x) -> (*int64 #r) { *x -> *r }\n    def caller() -> (*int64 #r) { f(1) -> *r }\n}\n",
    )
    .unwrap();
}

#[test]
fn unknown_bare_call_is_rejected() {
    let (_store, mut kv) = fresh_kv("unknown");
    let err = compile(&mut kv, "def t() -> () {\n    debugger()\n}\n").unwrap_err();
    assert!(err.contains("未定义函数 debugger"), "{err}");
    assert!(err.contains("未给出被调函数的完整路径"), "{err}");
}

#[test]
fn architecture_only_applies_to_implementations() {
    let signature = "def _fill() -> ()";
    for suffix in ["", " on cpu"] {
        let decl = kvlanglayout::parser::parse_rwkernel_declaration(&format!("{signature}{suffix}")).unwrap();
        assert_eq!(decl.architecture, "cpu");
    }
    for path in [
        "", "/gpu", "gpu/", "cpu//arm", "gpu/../nvidia", "gpu/nvidia/.", "GPU",
        "gpu/nvidia/Hopper", "cuda", "gpu/nvidia on gpu", "gpu/nvidia/cuda", "gpu/nvidia/rust", "gpu/nvidia/c",
    ] {
        let source = format!("{signature} on {path}");
        assert!(kvlanglayout::parser::parse_rwkernel_declaration(&source).is_err(), "{source}");
    }
    for invalid in [
        "def f() -> () on cpu {}",
        "def f() -> () { _fill() on gpu }",
        "def f() -> () { _fill() on gpu -> value:int64 }",
        "def f() -> () { _fill() -> value:int64 on gpu }",
    ] {
        assert!(kvlanglayout::vet(invalid).is_err(), "{invalid}");
    }
}
