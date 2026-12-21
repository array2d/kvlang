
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
        "lib p {\n    rwfunc helper_int(*int64 #x) -> (*int64 #r) { *x -> *r }\n    rwfunc caller() -> (*int64 #r) { helper_int(1) -> *r }\n}\n",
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
        "lib p {\n    rwfunc helper_int(*int64 #x) -> (*int64 #r) { *x -> *r }\n    rwfunc caller() -> (*int64 #r) { p/helper_int(1) -> *r }\n}\n",
    )
    .unwrap();
}

#[test]
fn global_bare_call_is_accepted() {
    let (_store, mut kv) = fresh_kv("global");
    compile(
        &mut kv,
        "rwfunc helper_int(*int64 #x) -> (*int64 #r) { *x -> *r }\nrwfunc caller() -> (*int64 #r) { helper_int(1) -> *r }\n",
    )
    .unwrap();
}

#[test]
fn calls_use_names_without_the_storage_prefix() {
    let (_store, mut library) = fresh_kv("absolute");
    for name in ["/lib/p/helper", "/lib/helper", "/lib/p/_helper", "/lib/_helper"] {
        let source = format!("rwfunc caller() -> () {{ {name}() }}\n");
        assert!(kvlanglayout::vet(&source).unwrap_err().contains("去掉 /lib/"));
        assert!(compile(&mut library, &source).unwrap_err().contains("去掉 /lib/"));
    }
}

#[test]
fn global_wins_over_same_package_function() {
    let (_store, mut kv) = fresh_kv("shadow");
    compile(
        &mut kv,
        "rwfunc f(*int64 #x) -> (*int64 #r) { *x -> *r }\nlib p {\n    rwfunc f(*int64 #x) -> (*int64 #r) { *x -> *r }\n    rwfunc caller() -> (*int64 #r) { f(1) -> *r }\n}\n",
    )
    .unwrap();
}

#[test]
fn unknown_bare_call_is_rejected() {
    let (_store, mut kv) = fresh_kv("unknown");
    let err = compile(&mut kv, "rwfunc t() -> () {\n    debugger()\n}\n").unwrap_err();
    assert!(err.contains("未定义函数 debugger"), "{err}");
    assert!(err.contains("未给出被调函数的完整路径"), "{err}");
}

#[test]
fn implementations_share_a_qualified_declaration_but_change_independently() {
    use kvlanglayout::{code::register_rwkernel, ffi::xh_body_slice};

    let (_store, mut library) = fresh_kv("implementations");
    let header = "// def rwkernel math/_neg(int64 #value) -> (int64 #result)";
    let rust = format!("{header}\npub fn rwkernel_neg(value: u64) -> u64 {{ value.wrapping_neg() }}\n");
    let cuda = format!("{header}\n__device__ unsigned long long rwkernel_neg(unsigned long long x) {{ return 0ULL - x; }}\n");
    let base = "/lib/math/_neg/.implementation";
    let time = format!("{base}/rust/‥ctime");
    let register = |library: &mut Kv, path: &str, compiler, source| {
        register_rwkernel(library, path.as_ref(), compiler, source, None, false)
    };
    let c = include_str!("../../rwkernel/_neg.c").replace("rwkernel _neg(", "rwkernel math/_neg(");
    register(&mut library, "_neg.c", "clang", &c).unwrap();
    assert_eq!(xh_body_slice(&library.get_one("/lib/math/_neg.src")), c.as_bytes());
    assert!(library.get_one("/lib/math/_neg/.implementation/c/source").is_empty());
    register(&mut library, "_neg.rs", "rustc", &rust).unwrap();
    let original = library.get_one(&time);
    register(&mut library, "_neg.cu", "nvcc", &cuda).unwrap();
    register(&mut library, "_neg.rs", "rustc", &rust).unwrap();
    assert_eq!(library.get_one(&time), original);
    for (language, compiler, source) in [("rust", "rustc", &rust), ("cuda", "nvcc", &cuda)] {
        for (field, value) in [("compiler", compiler), ("source", source.as_str())] {
            let wire = library.get_one(&format!("{base}/{language}/{field}"));
            assert_eq!(xh_body_slice(&wire), value.as_bytes());
        }
    }
    assert!(register(&mut library, "_neg.rs", "clang", &rust).is_err());
    assert!(register(&mut library, "_other.rs", "rustc", &rust).is_err());
    let wrong = rust.replace("int64 #value", "bool #value");
    assert!(register(&mut library, "_neg.rs", "rustc", &wrong).is_err());
    assert!(compile(&mut library, "rwkernel math/_neg(bool #value) -> (int64 #result)\n").is_err());
    assert_eq!(library.get_one(&time), original);
    register(&mut library, "_neg.rs", "rustc", &format!("{rust}\n")).unwrap();
    assert_ne!(library.get_one(&time), original);
}
