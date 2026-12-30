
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
    let generic = r##"def _fill() -> () { c = r#"void fill() {}"# }"##;
    let explicit = generic.replace("() { c", "() on cpu { c");
    let formatted = kvlanglayout::format(generic).unwrap();
    assert_eq!(kvlanglayout::format(&explicit).unwrap(), formatted);
    assert!(!formatted.contains(" on "), "{formatted}");
    assert!(kvlanglayout::vet(&format!("{generic}\n{explicit}")).unwrap_err().contains("duplicate"));
    let implementation = r##"def _fill() -> () on gpu/nvidia/hopper { cuda = r#"void fill() {}"# }"##;
    let formatted = kvlanglayout::format(implementation).unwrap();
    assert!(formatted.contains("on gpu/nvidia/hopper {"), "{formatted}");
    kvlanglayout::vet(&formatted).unwrap();
    for invalid in [
        "", "on", "on /gpu", "on gpu/", "on gpu//nvidia", "on gpu/../nvidia", "on gpu/nvidia/.",
        "on GPU", "on cpu", "on cpu/arm", "on gpu/nvidia2", "on gpu/nvidia/Hopper", "on cuda",
        "on gpu/nvidia on gpu", "on gpu/nvidia/cuda", "on gpu/nvidia/rust", "on gpu/nvidia/c",
    ] {
        let source = implementation.replace("on gpu/nvidia/hopper", invalid);
        assert!(kvlanglayout::vet(&source).is_err(), "{source}");
    }
    for invalid in [
        "def f() -> () on cpu {}",
        "def f() -> () { _fill() on gpu }",
        "def f() -> () { _fill() on gpu -> value:int64 }",
        "def f() -> () { _fill() -> value:int64 on gpu }",
        r##"def _fill() -> () on gpu { c = r#"void fill() {}"# }"##,
        r##"def _fill() -> () on cpu/c { c = r#"void fill() {}"# }"##,
    ] {
        assert!(kvlanglayout::vet(invalid).is_err(), "{invalid}");
    }
}

#[test]
fn specializations_share_one_signature_and_call_name() {
    let first = r##"def math/_fill(int64 #value) -> (inplace int64 #output) { c = r#"void fill() {}"# }"##;
    let second = r##"def math/_fill(int64) -> (inplace int64) on gpu/nvidia { cuda = r#"void fill_device() {}"# }"##;
    let specialized = second.replace("gpu/nvidia", "gpu/nvidia/hopper/sm_90");
    let caller = "def fill(*int64 #value) -> (inplace *int64 #out) { math/_fill(*value) -> *out }";
    let program = [first, second, &specialized, caller].join("\n");
    let formatted = kvlanglayout::format(&program).unwrap();
    assert_eq!(formatted.matches("def math/_fill").count(), 3, "{formatted}");
    kvlanglayout::vet(&formatted).unwrap();
    let (_store, mut library) = fresh_kv("specializations");
    compile(&mut library, &formatted).unwrap();
    let root = "/lib/math/_fill";
    let listing = kvlanglayout::printlib(&mut library, root);
    for (path, suffix) in [("cpu/c", ""), ("gpu/nvidia/cuda", " on gpu/nvidia"), ("gpu/nvidia/hopper/sm_90/cuda", " on gpu/nvidia/hopper/sm_90")] {
        let signature = format!("def math/_fill(int64 #value) -> (inplace int64 #output){suffix}");
        assert!(listing.lines().any(|line| line.ends_with(&signature)), "{listing}");
        assert!(!library.get_one(&format!("{root}/.implementation/{path}/‥ctime")).is_empty());
    }
    assert!(library.get_one(&format!("{root}/.isa")).is_empty());
    let call = library.get_one("/lib/fill/.text/@[2]int32:1,0");
    assert!(kvlanglayout::kvkind::rwkernel_sig(&call).contains("math/_fill"));
    for invalid in [
        second.replace("inplace ", ""),
        second.replace("(int64)", "(optional int64)"),
        second.replace("(int64)", "(int64...)"),
        second.replace("(int64)", "(float64)"),
        second.replace("(int64)", "(int64, int64)"),
        second.replace("(int64) -> (inplace int64)", "(int64, int64) -> ()"),
    ] {
        let error = kvlanglayout::vet(&format!("{first}\n{invalid}")).unwrap_err();
        assert!(error.contains("conflicting rwkernel declaration"), "{error}");
    }
}

#[test]
fn only_changes_to_the_most_specific_architecture_retire_the_selected_binary() {
    use kvlanglayout::ffi::{new_char_byte, xh_body_slice};

    let (_store, mut library) = fresh_kv("architecture-owner");
    let generic = r##"def math/_sum() -> () on gpu/nvidia { cuda = r#"void add() {}"# }"##;
    let hopper = generic.replace("gpu/nvidia", "gpu/nvidia/hopper").replace("add()", "specialized()");
    let exact = hopper.replace("hopper", "hopper/sm_90");
    let root = "/lib/math/_sum";
    let selector = format!("{root}/.isa");
    let time = format!("{root}/.implementation/gpu/nvidia/hopper/cuda/‥ctime");
    let source = format!("{root}/.src/gpu/nvidia/hopper/cuda/sum.cu");
    let selected = b"gpu/nvidia/hopper/sm_90";
    compile(&mut library, generic).unwrap();
    new_char_byte(&mut library, &selector, selected, "[]char/utf8").unwrap();
    compile(&mut library, &hopper).unwrap();
    assert!(library.get_one(&selector).is_empty());
    let original = library.get_one(&time);
    assert_eq!(xh_body_slice(&library.get_one(&source)), b"void specialized() {}");
    new_char_byte(&mut library, &selector, selected, "[]char/utf8").unwrap();
    for other in [&hopper, &generic.replace("add()", "sum_all()"), &exact.replace("sm_90", "sm_9")] {
        compile(&mut library, other).unwrap();
        assert_eq!(xh_body_slice(&library.get_one(&selector)), selected);
        assert_eq!(library.get_one(&time), original);
    }
    compile(&mut library, &hopper.replace("specialized()", "sum_hopper()")).unwrap();
    assert!(library.get_one(&selector).is_empty());
    assert_ne!(library.get_one(&time), original);
    new_char_byte(&mut library, &selector, selected, "[]char/utf8").unwrap();
    compile(&mut library, &exact).unwrap();
    assert!(library.get_one(&selector).is_empty());
    assert_eq!(xh_body_slice(&library.get_one(&source)), b"void sum_hopper() {}");
}

#[test]
fn static_c_bindings_pick_the_most_specific_complete_scope() {
    use kvlanglayout::code::{cpu_bindings, implementation_sources};
    use std::path::Path;

    let implementation = |path, scope, header| (
        "math/_neg.c", Path::new(path),
        format!("// def math/_neg(int64 #input) -> (int64 #out) on {scope}\n{header}\nvoid negate() {{}}"),
    );
    let generic = implementation("base/math/_neg.c", "cpu", "");
    let arm = implementation("arm/math/_neg.c", "cpu/arm", "#include <rwkernel_slot.h>");
    let specific = implementation("native/math/_neg.c", "cpu/arm/aarch64", "#include \"kvlang_runtime.h\"");
    let mut candidates = [specific, generic, arm];
    for _ in 0..2 {
        for (architecture, target, expected) in [
            ("cpu/arm/aarch64", "host", "native/math/_neg.c"),
            ("cpu/arm/aarch64_extra", "slot", "arm/math/_neg.c"),
            ("cpu/arm64", "compute", "base/math/_neg.c"),
        ] {
            let selected = cpu_bindings(architecture, &candidates).unwrap();
            assert_eq!(selected.len(), 1);
            let binding = &selected[0];
            assert_eq!(binding.signature.name, "math/_neg");
            assert_eq!(binding.path, Path::new(expected));
            assert_eq!(binding.target, target);
            let source = &candidates.iter().find(|source| source.1 == binding.path).unwrap().2;
            assert_eq!(binding.digest, implementation_sources(Some(binding.path), source).unwrap().1);
        }
        candidates.reverse();
    }
}

#[test]
fn static_c_bindings_validate_every_candidate_before_selection() {
    use kvlanglayout::code::cpu_bindings;
    use std::path::Path;

    let generic = ("math/_neg.c", Path::new("one/math/_neg.c"), "// def math/_neg(int64) -> (int64) on cpu\nvoid negate() {}".to_string());
    let sibling = ("math/_neg.c", Path::new("two/math/_neg.c"), generic.2.replace("on cpu", "on cpu/x86"));
    for target in ["cpu//arm", "cpu/", "cpu/C", "cpu/c"] {
        let error = cpu_bindings(target, std::slice::from_ref(&generic)).err().unwrap();
        assert!(error.contains("架构路径"), "{error}");
    }
    for (sources, expected) in [
        (vec![sibling.clone()], "no C implementation"),
        (vec![generic.clone(), (sibling.0, sibling.1, generic.2.clone())], "duplicate definition"),
        (vec![generic.clone(), ("_neg.c", sibling.1, sibling.2.clone())], "expected math/_neg.c"),
        (vec![generic, (sibling.0, sibling.1, sibling.2.replace("int64", "float64"))], "conflicting rwkernel declaration"),
    ] {
        let error = cpu_bindings("cpu/arm/aarch64", &sources).err().unwrap();
        assert!(error.contains(expected), "{error}");
    }
}

#[test]
fn machine_declarations_are_checked_before_writing_the_batch() {
    use kvlanglayout::code::register_rwkernels;
    use std::path::Path;

    let (_store, mut library) = fresh_kv("machine-batch");
    let file = Path::new("one/_fill.c");
    let original = "// def _fill(int64 #value) -> ()\nvoid fill(long value) {}";
    for (second, expected) in [
        (original, "duplicate definition"),
        ("// def _fill(int64 #value) -> () on cpu\nvoid fill(long value) {}", "duplicate definition"),
        ("// def _fill() -> () on cpu//arm\nvoid fill() {}", "架构路径"),
        ("// def _fill() -> () on cpu/x86\nvoid fill() {}", "conflicting rwkernel declaration"),
        ("// def _fill(int64 #value) -> () on gpu\nvoid fill(long value) {}", "unsupported c"),
    ] {
        let second_file = Path::new("two/_fill.c");
        let error = register_rwkernels(&mut library, [
            (file, "clang", original, false),
            (second_file, "clang", second, false),
        ]).unwrap_err();
        assert!(error.contains(expected) && error.contains("two/_fill.c:1:"), "{error}");
        assert!(library.get_one("/lib/_fill").is_empty());
    }
    let c = (file, "clang", original, false);
    let rust = (Path::new("two/_fill.rs"), "rustc", "// def _fill(int64) -> () on cpu\nfn fill() {}", false);
    for order in [[c, rust], [rust, c]] {
        let error = register_rwkernels(&mut library, order).unwrap_err();
        assert!(error.contains("ambiguous implementations on cpu"), "{error}");
        assert!(library.get_one("/lib/_fill").is_empty());
    }
    register_rwkernels(&mut library, [c]).unwrap();
    let error = register_rwkernels(&mut library, [rust]).unwrap_err();
    assert!(error.contains("ambiguous implementations on cpu"), "{error}");
    let inline = r##"def _first() -> () on cpu { c = r#"void first() {}"# }
def _fill(int64 #value) -> () on cpu { c = r#"void fill(long value) {}"# }"##;
    assert!(compile(&mut library, inline).unwrap_err().contains("inline and file"));
    assert!(library.get_one("/lib/_first").is_empty());
}

#[test]
fn cpu_dispatch_roles_are_independent_of_source_location() {
    use kvlanglayout::{code::register_rwkernel, ffi::xh_body_slice};

    let (_store, mut library) = fresh_kv("dispatch");
    for (role, header) in [("compute", ""), ("host", "#include \"kvlang_runtime.h\""), ("slot", "#include <rwkernel_slot.h>")] {
        let source = format!("// def _{role}() -> () on cpu\n{header}\nvoid {role}() {{}}");
        let base = format!("/lib/_{role}/.implementation/cpu/c");
        let register = |library: &mut Kv, directory| {
            let path = format!("{directory}/_{role}.c");
            register_rwkernel(library, path.as_ref(), "clang", &source, false).unwrap();
        };
        register(&mut library, "original");
        let time = library.get_one(&format!("{base}/‥ctime"));
        assert_eq!(xh_body_slice(&library.get_one(&format!("{base}/target"))), role.as_bytes());
        register(&mut library, "relocated");
        assert_eq!(library.get_one(&format!("{base}/‥ctime")), time);
    }
}

#[test]
fn implementations_share_a_qualified_declaration_but_change_independently() {
    use kvlanglayout::{code::register_rwkernel, ffi::xh_body_slice};

    let (_store, mut library) = fresh_kv("implementations");
    let header = "// def math/_neg(int64 #value) -> (int64 #result)";
    let rust = format!("{header} on cpu/arm\npub fn rwkernel_neg(value: u64) -> u64 {{ value.wrapping_neg() }}\n");
    let cuda = format!("{header} on gpu/nvidia\n__device__ unsigned long long rwkernel_neg(unsigned long long x) {{ return 0ULL - x; }}\n");
    let base = "/lib/math/_neg/.implementation";
    let time = format!("{base}/cpu/arm/rust/‥ctime");
    let register = |library: &mut Kv, path: &str, compiler, source| {
        register_rwkernel(library, path.as_ref(), compiler, source, false)
    };
    let c = format!("{header} on cpu\n#include <stdint.h>\nuint64_t rwkernel_neg(uint64_t value) {{ return 0 - value; }}\n");
    register(&mut library, "_neg.c", "clang", &c).unwrap();
    assert_eq!(xh_body_slice(&library.get_one("/lib/math/_neg/.src/cpu/c/neg.c")), c.as_bytes());
    assert_eq!(xh_body_slice(&library.get_one(&format!("{base}/cpu/c/origin"))), b"file");
    assert!(library.get_one(&format!("{base}/cpu/c/source")).is_empty());
    let extra = "/lib/math/_neg/.src/cpu/c/old/extra.h";
    kvlanglayout::ffi::new_char_byte(&mut library, extra, b"old", "[]char/utf8").unwrap();
    let before = library.get_one(&format!("{base}/cpu/c/‥ctime"));
    register(&mut library, "_neg.c", "clang", &c).unwrap();
    assert!(library.get_one(extra).is_empty());
    assert_ne!(library.get_one(&format!("{base}/cpu/c/‥ctime")), before);
    let selector = "/lib/math/_neg/.isa";
    kvlanglayout::ffi::new_char_byte(&mut library, selector, b"cpu/arm/aarch64", "[]char/utf8").unwrap();
    register(&mut library, "_neg.rs", "rustc", &rust).unwrap();
    assert!(library.get_one(selector).is_empty());
    let original = library.get_one(&time);
    register(&mut library, "_neg.cu", "nvcc", &cuda).unwrap();
    register(&mut library, "_neg.rs", "rustc", &rust).unwrap();
    assert_eq!(library.get_one(&time), original);
    for (implementation, compiler, extension, source) in [("cpu/arm/rust", "rustc", "rs", &rust), ("gpu/nvidia/cuda", "nvcc", "cu", &cuda)] {
        let wire = library.get_one(&format!("{base}/{implementation}/compiler"));
        assert_eq!(xh_body_slice(&wire), compiler.as_bytes());
        let wire = library.get_one(&format!("/lib/math/_neg/.src/{implementation}/neg.{extension}"));
        assert_eq!(xh_body_slice(&wire), source.as_bytes());
    }
    assert!(register(&mut library, "_neg.rs", "clang", &rust).is_err());
    assert!(register(&mut library, "_other.rs", "rustc", &rust).is_err());
    let wrong = rust.replace("int64 #value", "bool #value");
    assert!(register(&mut library, "_neg.rs", "rustc", &wrong).is_err());
    let conflict = r##"def math/_neg(bool #value) -> (int64 #result) on cpu/x86 { c = r#"void neg() {}"# }"##;
    assert!(compile(&mut library, conflict).unwrap_err().contains("conflicting rwkernel declaration"));
    assert_eq!(library.get_one(&time), original);
    register(&mut library, "_neg.rs", "rustc", &format!("{rust}\n")).unwrap();
    assert_ne!(library.get_one(&time), original);

    for (architecture, inactive, active, ending) in [
        ("gpu/nvidia/turing/sm_75", ("_neg.c", "clang", &c), ("_neg.cu", "nvcc", &cuda), "\n"),
        ("cpu/x86/x86_64", ("_neg.cu", "nvcc", &cuda), ("_neg.c", "clang", &c), "\n\n"),
    ] {
        kvlanglayout::ffi::new_char_byte(&mut library, selector, architecture.as_bytes(), "[]char/utf8").unwrap();
        for (path, compiler, source) in [inactive, active] {
            let updated = format!("{source}{ending}");
            register_rwkernel(&mut library, path.as_ref(), compiler, &updated, false).unwrap();
            if path == inactive.0 {
                assert_eq!(xh_body_slice(&library.get_one(selector)), architecture.as_bytes());
            } else {
                assert!(library.get_one(selector).is_empty());
            }
        }
    }
}
