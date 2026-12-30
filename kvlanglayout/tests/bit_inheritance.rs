mod support;

use kvlanglayout::{compile, init_dirs, kvkind, parser, Kv};
use support::TempDirectory;

fn library(directory: &TempDirectory) -> Kv {
    let mut library = Kv::conn(&directory.dsn());
    init_dirs(&mut library).unwrap();
    for source in [
        include_str!("../../rwkernel/xvalue/_langtype.c"),
        include_str!("../../rwkernel/xvalue/_bodylen.c"),
        include_str!("../../rwkernel/_println.c"),
        include_str!("../../rwkernel/ndarray/_at.c"),
    ] {
        support::declare(&mut library, source.lines().next().unwrap().strip_prefix("// ").unwrap());
    }
    library
}

#[test]
fn numeric_siblings_keep_their_type() {
    let directory = TempDirectory::new("bit_tutorial");
    let mut store = library(&directory);
    let source = include_str!("../../tutorial/cpu/10-types/10-bit-inheritance.kv");
    compile(&mut store, source).unwrap();
    for (name, kind, pointer) in [
        ("xvalue/_bodylen", "[]bit", ""), ("xvalue/_langtype", "[]bit", ""),
        ("inspect", "[]bit", "*"), ("one_bit", "[1]bit", "*"), ("word", "[64]bit", "*"),
    ] {
        let cell = store.get_one(&format!("/lib/{name}/.param/@[2]int32:0,-1"));
        let parameter = kvkind::def_param_full(&cell).unwrap();
        assert_eq!(parameter.by_ref, pointer);
        assert_eq!(parameter.ty, kind);
    }
}

#[test]
fn read_constraint_is_not_a_value_type() {
    let directory = TempDirectory::new("bit_grammar");
    let mut store = library(&directory);
    for declaration in [
        "def f(*bit #x) -> () {}",
        "def f(*[+]bit #x) -> () {}",
        "def f(*[1,8]bit #x) -> () {}",
        "def f(*[08]bit #x) -> () {}",
        "def f(*[18446744073709551616]bit #x) -> () {}",
        "def f(**[]bit #x) -> () {}",
        "def f() -> (*[]bit #x) {}",
        "def f() -> (inplace *[8]bit #x) {}",
        "def f() -> () { 1 -> x:[]bit }",
        "def f() -> () { [1] -> x:[64]bit }",
        "def f(*[]bit #x) -> () { *x + 1 -> n:int64 }",
        "def f(*[]bit #x) -> () { ndarray/_at(*x, 0) -> n:int64 }",
        "def f(*[]bit #x) -> () { 1 -> *x }",
    ] {
        assert!(compile(&mut store, declaration).is_err(), "{declaration}");
        assert!(store.get_one("/lib/f/").is_empty());
    }
    for target in ["[]bit", "inplace [64]bit", "int64|[]bit"] {
        let signature = format!("def _bad() -> ({target} #out)");
        assert!(parser::parse_rwkernel_declaration(&signature).is_err(), "{signature}");
    }
}

#[test]
fn bit_width_is_logical_and_acceptance_is_directional() {
    let directory = TempDirectory::new("bit_width");
    let mut store = library(&directory);
    for (index, (expected, actual, ok)) in [
        ("[]bit", "bool", true),
        ("[1]bit", "bool", true),
        ("[8]bit", "bool", false),
        ("[8]bit", "[8]bool", true),
        ("[8]bit", "float8/e4m3", true),
        ("[64]bit", "int64", true),
        ("[64]bit", "float64", true),
        ("[64]bit", "[2,2]float16", true),
        ("[64]bit", "[2,2]float32", false),
        ("[64]bit", "[8]char/utf8", true),
        ("[64]bit", "[2]char/utf32", true),
        ("[64]bit", "[]int64", true),
        ("[7]bit", "[]uint8", false),
        ("[0]bit", "[0]uint8", true),
        ("[64]bit", "[]bit", false),
        ("[0]bit", "[]bit", false),
        ("[]bit", "[64]bit", true),
        ("[64]bit", "[32]bit", false),
        ("int64", "[64]bit", false),
        ("float64", "int64", false),
        ("[]bit", "map", false),
        ("[]bit", "'[int64]'int64", false),
        ("[]bit", "*int64", false),
        ("[64]bit", "[18446744073709551615,2]uint8", false),
    ].into_iter().enumerate() {
        let suffix = if actual.starts_with('\'') || actual == "map" { "/" } else { "" };
        let source = format!("def read{index}(*{expected} #v) -> () {{}}\n\
            def pass{index}(*{actual} #x) -> () {{ read{index}(*x{suffix}) }}");
        let result = compile(&mut store, &source);
        assert_eq!(result.is_ok(), ok, "{source}\n{result:?}");
    }
}
