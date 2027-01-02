pub mod support;

use kvlanglayout::{compile, init_dirs, kvkind, Kv};
use std::path::PathBuf;
use std::process::Command;

fn bin() -> &'static str {
    env!("CARGO_BIN_EXE_kvlanglayout")
}

fn temp_file(tag: &str, src: &str) -> PathBuf {
    let path = std::env::temp_dir().join(format!(
        "kvlanglayout_unionmsg_{}_{}.kv",
        tag,
        std::process::id()
    ));
    let _ = std::fs::remove_file(&path);
    std::fs::write(&path, src).unwrap();
    path
}

fn dsn(tag: &str) -> String {
    kvlanglayout::ffi::test_dsn(&format!("unionmsg_{tag}"))
}

struct TempStore(String);

impl Drop for TempStore {
    fn drop(&mut self) {
        kvlanglayout::ffi::remove_test_store(&self.0);
    }
}

fn fresh_kv(tag: &str) -> (TempStore, Kv) {
    let dsn = kvlanglayout::ffi::test_dsn(&format!("union_{tag}"));
    let store = TempStore(dsn.clone());
    kvlanglayout::ffi::remove_test_store(&dsn);

    let mut kv = Kv::conn(&dsn);
    init_dirs(&mut kv).unwrap();
    (store, kv)
}

#[test]
fn ndarray_elements_share_the_array_type() {
    let (_store, mut library) = fresh_kv("ndarray_elements");
    for source in [
        include_str!("../../rwkernel/ndarray/_at.c"),
        include_str!("../../rwkernel/ndarray/_set.c"),
        include_str!("../../rwkernel/ndarray/_fill.c"),
        include_str!("../../rwkernel/ndarray/_numel.c"),
        include_str!("../../rwkernel/ndarray/_shape.c"),
    ] {
        support::declare(&mut library, source.lines().next().unwrap().strip_prefix("// ").unwrap());
    }
    for kind in ["bool", "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64",
                 "float16", "bfloat16", "float32", "float64"] {
        compile(&mut library, &format!("def pass_{kind}(*[2,3]{kind} #source) -> (*[2]{kind} #target) {{
            ndarray/_numel(*source) -> (length:int64)
            ndarray/_shape(*source) -> (dimensions:[]int64)
            (*target)[0] = (*source)[1,2]
            ndarray/_set(1, ndarray/_at(*source, 0, 1)) -> (*target)
        }}")).unwrap();
    }
    compile(&mut library, "def dynamic(*[2,+,3]float32 #source, *int64 #i) -> (*float32 #result) {
        *result = (*source)[1,*i,5,2]
    }").unwrap();
    for source in [
        "def read(*[2]float32 #source) -> (*int32 #result) { ndarray/_at(*source, 0) -> (*result) }",
        "def rank(*[1,1]float32 #source) -> (*float32 #result) { *result = (*source)[0] }",
        "def rankwrite() -> (*[1]uint8 #target) { (*target)[0,0] = 1 }",
        "def range(*[1]float32 #source) -> (*float32 #result) { ndarray/_at(*source, 1) -> (*result) }",
        "def negative() -> (*[2]uint8 #target) { (*target)[-1] = 1 }",
        "def trailing(*[+,3]int16 #source) -> (*int16 #result) { *result = (*source)[1,2,3] }",
        "def missingvalue() -> (*[2]uint8 #target) { ndarray/_set() -> (*target) }",
        "def write(*[2]bfloat16 #source) -> (*[2]float16 #target) { (*target)[0] = (*source)[0] }",
        "def fill(*int64 #source) -> (*[2]bool #target) { ndarray/_fill(*source) -> (*target) }",
        "def offset(*float32 #value) -> (*[2]float32 #target) { ndarray/_set(0.0, *value) -> (*target) }",
        "def missing(*[2]int32 #source) -> (*int32 #target) { ndarray/_at(*source) -> (*target) }",
        "def overflow() -> (*[2]uint8 #target) { (*target)[0] = 256 }",
    ] {
        assert!(compile(&mut library, source).unwrap_err().contains("TypeError"), "{source}");
    }
    for (kind, literal, bytes) in [
        ("float32", "1.25", 1.25f32.to_le_bytes().to_vec()),
        ("float16", "1.25", vec![0, 61]),
        ("bfloat16", "1.25", vec![160, 63]),
        ("uint8", "255", vec![255]),
    ] {
        let function = format!("literal_{kind}");
        compile(&mut library, &format!("def {function}() -> (*[2]{kind} #result) {{
            ndarray/_fill({literal}, {literal}) -> (*result)
            (*result)[0] = {literal}
        }}")).unwrap();
        let text = format!("/lib/{function}/.text/@[2]int32:");
        assert_eq!(library.langtype_of(&format!("{text}2,-1")), "int64");
        for cell in ["1,-1", "1,-2", "2,-2"] {
            let key = format!("{text}{cell}");
            assert_eq!(library.langtype_of(&key), kind);
            assert_eq!(kvkind::body(&library.get_one(&key)), bytes);
        }
    }
}

#[test]
fn union_members_accepted() {
    let (_store, mut kv) = fresh_kv("ok");
    support::declare(&mut kv, "def _f(int64|float64 #x) -> (int64 #r)");
    compile(
        &mut kv,
        "def g() -> () {\n    _f(1) -> (result:int64)\n}\n",
    )
    .unwrap();
    compile(
        &mut kv,
        "def h() -> () {\n    _f(1.5) -> (result:int64)\n}\n",
    )
    .unwrap();
    compile(
        &mut kv,
        "def i(*int64 #v) -> () {\n    _f(*v) -> (result:int64)\n}\n",
    )
    .unwrap();
}

#[test]
fn union_non_members_rejected() {
    let (_store, mut kv) = fresh_kv("bad");
    support::declare(&mut kv, "def _f(int64|float64 #x) -> (int64 #r)");
    assert!(compile(
        &mut kv,
        "def g() -> () {\n    _f(true) -> ()\n}\n"
    )
    .is_err());
    assert!(compile(
        &mut kv,
        "def h() -> () {\n    a:int32 = 1\n    _f(a) -> ()\n}\n"
    )
    .is_err());
    assert!(compile(
        &mut kv,
        "def i() -> () {\n    _f(\"s\") -> ()\n}\n"
    )
    .is_err());
}

#[test]
fn union_pointer_and_string_members() {
    let (_store, mut kv) = fresh_kv("ptr");
    compile(&mut kv, "def P/ {\n\tx:int64 = 0\n}\n").unwrap();
    support::declare(&mut kv, "def _f(P/|int64 #p) -> ()");
    compile(&mut kv, "def g() -> () {\n    _f(1) -> ()\n}\n").unwrap();
    support::declare(&mut kv, "def _f2([]char/utf8|int64 #s) -> ()");
    compile(&mut kv, "def h() -> () {\n    _f2(\"x\") -> ()\n}\n").unwrap();
}

#[test]
fn union_mismatch_reports_both_sides() {
    let file = temp_file(
        "bad",
        "def g() -> () {\n    _f(true) -> ()\n}\n",
    );
    let db = dsn("bad");
    {
        let mut library = Kv::conn(&db);
        init_dirs(&mut library).unwrap();
        support::declare(&mut library, "def _f(int64|float64 #x) -> (int64 #r)");
    }
    let out = Command::new(bin()).arg(&file).arg(&db).output().unwrap();
    assert!(!out.status.success());
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        err.contains("cannot pass bool to int64|float64 (parameter x)"),
        "stderr: {err}"
    );
    let _ = std::fs::remove_file(&file);
    kvlanglayout::ffi::remove_test_store(&db);
}

#[test]
fn kernel_parameters_match_each_position() {
    let (_store, mut library) = fresh_kv("positions");
    support::declare(&mut library, "def math/_choose(int64|float64 #x, float64 #y) -> (int64 #result)");
    for (index, arguments) in ["2, 1.0", "3.0, 1.0"].iter().enumerate() {
        let source = format!("def valid{index}() -> () {{ math/_choose({arguments}) -> (result:int64) }}\n");
        compile(&mut library, &source).unwrap();
    }
    for call in ["math/_choose(1) -> ()", "math/_choose(1, 2.0, 3) -> ()", "_outer(math/_choose(2, 1)) -> ()"] {
        let source = format!("def wrong() -> () {{ {call} }}\n");
        assert!(compile(&mut library, &source).is_err(), "{call}");
    }
    for arguments in ["true, 2.0", "2, 1", "3.0, *x", "2, 1 + 1"] {
        let source = format!("def wrong(*int64 #x) -> () {{ math/_choose({arguments}) -> () }}\n");
        let error = compile(&mut library, &source).expect_err(arguments);
        assert!(error.contains("cannot pass"), "{arguments}: {error}");
    }
}

#[test]
fn function_bindings_use_the_same_types_and_locations_across_files() {
    let declaration = "lib typed/ {\ndef check(*'int64'int64 #table, *[2]int64 #pair, *float64 #number) -> (*int64 #result) {\n*result = 1\n}\n}\n";
    for origin in ["source", "stored"] {
        let (_store, mut library) = fresh_kv(&format!("function_{origin}"));
        let (prefix, line) = if origin == "stored" {
            compile(&mut library, declaration).unwrap();
            ("", 4)
        } else {
            (declaration, 9)
        };
        let caller = |arguments, result| format!("{prefix}def test() -> () {{\nintegers/:'int64'int64 = {{}}\nstrings/:'[]char/utf8'int64 = {{}}\ntyped/check({arguments}) -> (value:{result})\n}}\n");
        compile(&mut library, &caller("integers/, [1,2], 2.0", "int64")).unwrap();
        let saved = library.get_one("/lib/test/.src");
        for (arguments, result, reason) in [
            ("strings/, [1,2], 2.0", "int64", "cannot pass '[]char/utf8'int64 to 'int64'int64"),
            ("integers/, [1,2,3], 2.0", "int64", "cannot pass [3]int64 to [2]int64"),
            ("integers/, [1,2], 2", "int64", "cannot pass int64 to float64"),
            ("integers/, [1,2], 1+2", "int64", "cannot pass int64 to float64"),
            ("integers/, [1,2], 2.0", "float64", "cannot write int64 to float64"),
        ] {
            let error = compile(&mut library, &caller(arguments, result)).unwrap_err();
            assert!(error.contains(&format!("{line}:1: test: typed/check: TypeError: {reason}")), "{error}");
            assert_eq!(library.get_one("/lib/test/.src"), saved);
        }
    }
}

#[test]
fn validate_the_resolved_kernel_and_its_destination() {
    let (_store, mut library) = fresh_kv("resolved");
    support::declare(&mut library, "def _add(int64 #a, int64 #b) -> (int64 #r)");
    support::declare(&mut library, "def _sqrt(float64 #x) -> (float64 #r)");
    compile(&mut library, "def join() -> () { text:[]char/utf32 = \"a\" + \"b\" }\n").unwrap();
    for call in ["value:float64 = √(144)", "_sqrt(144) -> (value:float64)", "_sqrt(1 + 2) -> (value:float64)"] {
        let source = format!("def wrong() -> () {{ {call} }}\n");
        let error = compile(&mut library, &source).expect_err(call);
        assert!(error.contains("cannot pass int64 to float64"), "{error}");
    }
    for source in [
        "def wrong() -> () { _sqrt(144.0) -> (value:int64) }\n",
        "def wrong() -> (*int64 #result) { _sqrt(144.0) -> (*result) }\n",
    ] {
        let error = compile(&mut library, source).expect_err(source);
        assert!(error.contains("cannot write float64 to int64"), "{error}");
    }
}

#[test]
fn kernel_nicknames_do_not_change_parameter_keys() {
    let (_store, mut library) = fresh_kv("names");
    for declaration in [
        "def _sum(int64 #left, int64 #right) -> (int64 #total)",
        "def _sum(int64, int64 #right) -> (int64)",
        "def _sum(int64, int64) -> (int64)",
    ] {
        support::declare(&mut library, declaration);
        for key in ["@[2]int32:0,-1", "@[2]int32:0,-2", "@[2]int32:0,1"] {
            let path = format!("/lib/_sum/.param/{key}");
            assert_eq!(library.langtype_of(&path), "def langtype");
            assert_eq!(kvkind::def_param_full(&library.get_one(&path)).unwrap().value_type(), "int64");
        }
        for nickname in ["left", "right", "total"] {
            assert!(library.get_one(&format!("/lib/_sum/{nickname}")).is_empty());
        }
    }
}

#[test]
fn kernel_union_result_uses_the_declared_write_slot() {
    let (_store, mut library) = fresh_kv("result");
    support::declare(&mut library, "def _add(int64|float64, int64|float64) -> (int64|float64)");
    let source = "def sum(*int64 #a, *int64 #b) -> (*int64 #result) { _add(*a, *b) -> (*result) }";
    compile(&mut library, source).unwrap();
    let result = library.get_one("/lib/sum/.text/@[2]int32:1,1");
    assert_eq!(kvkind::write_slot_name(&result), ("*[0,1]".into(), "int64".into()));
    assert_eq!(kvkind::body(&library.get_one("/lib/sum/.src")), source.as_bytes());
}

#[test]
fn float32_arithmetic_keeps_one_concrete_type() {
    let (_store, mut library) = fresh_kv("float32");
    for source in [include_str!("../../rwkernel/_add.c"), include_str!("../../rwkernel/_eq.c")] {
        support::declare(&mut library, source.lines().next().unwrap().strip_prefix("// ").unwrap());
    }
    for (operation, output) in [("_add", "float32"), ("_eq", "bool")] {
        let source = format!("def test(*float32 #a) -> (*{output} #r) {{ {operation}(*a, 2.5) -> (*r) }}");
        compile(&mut library, &source).unwrap();
        let slot = library.get_one("/lib/test/.text/@[2]int32:1,-2");
        assert_eq!(library.langtype_of("/lib/test/.text/@[2]int32:1,-2"), "float32");
        assert_eq!(kvkind::body(&slot), 2.5f32.to_le_bytes());
    }
    for (operation, output) in [
        ("*r = *a + *b", "float32"), ("_add(*a, *b) -> (*r)", "float32"), ("_add(*a, *a) -> (*r)", "float64"),
        ("*r = *a == *b", "bool"), ("_eq(*a, *b) -> (*r)", "bool"), ("_eq(*a, 1) -> (*r)", "bool"),
    ] {
        let source = format!("def test(*float32 #a, *float64 #b) -> (*{output} #r) {{ {operation} }}");
        let error = compile(&mut library, &source).unwrap_err();
        assert!(error.contains("TypeError"), "{source}: {error}");
    }
}

#[test]
fn concatenation_requires_one_encoding() {
    let (_store, mut library) = fresh_kv("encoding");
    for left in ["ascii", "utf8", "utf32"] {
        for right in ["ascii", "utf8", "utf32"] {
            for expression in [format!("text:[]char/{left} = *a + *b"), format!("string/_concat(*a, *b) -> (text:[]char/{left})")] {
                let source = format!("def join(*[]char/{left} #a, *[]char/{right} #b) -> () {{ {expression} }}\n");
                assert_eq!(compile(&mut library, &source).is_ok(), left == right, "{source}");
            }
        }
    }
    for source in [
        "def f() -> () { text:[]char/ascii = \"中\" }",
        "def f() -> () { text:[]char/utf8 = \"a\" + \"b\" }",
    ] {
        assert!(compile(&mut library, source).is_err(), "{source}");
    }
}
