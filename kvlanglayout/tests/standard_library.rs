pub mod support;

use kvlanglayout::{code, compile, format, init_dirs, kvkind, printlib, standard_library, Kv};
use support::TempDirectory;

#[test]
fn numbered_calls_preserve_literals_member_keys_and_original_slots() {
    let directory = TempDirectory::new("numbered_calls");
    let mut library = Kv::conn(&directory.dsn());
    init_dirs(&mut library).unwrap();
    support::load_signatures(&mut library, &["_add", "_copy", "map/_new", "kvlang/_resolvekey", "stdio/_write"]);
    let source = r#"
def 1(*int64 #न्यूनतम) -> (*int64 #á) { *á = *न्यूनतम + 1 }
lib skeleton/ { def 1(*int64 #数) -> (*int64 #结果) { *结果 = *数 + 2 } }
def test() -> () {
    values/:'[int64]'int64 = {}
    values/1 = 7
    stdio/_write(" ", "", 1(values/1), skeleton/1(values/1), 1)
}"#;
    let formatted = format(source).unwrap();
    assert!(formatted.contains("1(values/1), skeleton/1(values/1), 1)"));
    compile(&mut library, &formatted).unwrap();
    for name in ["1", "skeleton/1"] {
        code::checked_function(&library, name).unwrap();
        let listing = printlib(&mut library, &format!("/lib/{name}/"));
        assert!(listing.contains("*[0,-1]") && listing.contains("*[0,1]"), "{listing}");
    }
    for invalid in ["0", "01", "1.0", "1e3", "skeleton/00", "1/component"] {
        let definition = format!("def {invalid}() -> () {{}}");
        assert!(compile(&mut library, &definition).is_err(), "{definition}");
    }
    for nickname in ["1value", "\u{301}a", "value$", "name\u{202e}"] {
        let definition = format!("def invalid(*int64 #{nickname}) -> () {{}}");
        assert!(compile(&mut library, &definition).is_err(), "{definition}");
    }
}

fn library(directory: &TempDirectory) -> Kv {
    let mut library = Kv::conn(&directory.dsn());
    init_dirs(&mut library).unwrap();
    support::load_signatures(&mut library, &["_copy", "_sub"]);
    library
}

#[test]
fn translations_are_checked_before_any_publication() {
    let directory = TempDirectory::new("translation_errors");
    let mut library = library(&directory);
    let implementation = "def 1(*int64 #x, *int64 #y) -> (*int64 #z) { *z = *x - *y }";
    let valid = "def 差(*int64 #甲, *int64 #乙) -> (*int64 #结果) { *结果 = 1(*甲, *乙) }";
    for invalid in [
        valid.replace("(*甲, *乙)", "(*乙, *甲)"),
        valid.replace("(*甲, *乙)", "(*甲, *甲)"),
        valid.replace("1(", "2("),
        valid.replace("1(", "1 + 1("),
        valid.replace("int64 #甲", "float64 #甲"),
        valid.replace("*int64 #甲", "optional *int64 #甲"),
        valid.replace(") {", ") on gpu {"),
        valid.replace("def 差", "def 2"),
        format!("{valid}\n{}", valid.replace('差', "减")),
        format!("{valid}\nvalue:int64 = 1"),
    ] {
        let error = standard_library::compile(&mut library, Some(implementation), &[valid, &invalid]);
        assert!(error.is_err(), "{invalid}");
        assert!(library.get_one("/lib/差/.src").is_empty());
        assert!(library.get_one("/lib/1/.src").is_empty());
    }
    standard_library::compile(&mut library, Some(implementation), &[valid]).unwrap();
    assert_eq!(kvkind::body(&library.get_one("/lib/差/.src")), valid.as_bytes());
    let time = library.get_one("/lib/差/‥ctime");
    assert!(!time.is_empty());
    let synonym = valid.replace('甲', "左").replace('乙', "右");
    standard_library::compile(&mut library, Some(implementation), &[&synonym]).unwrap();
    assert_eq!(library.get_one("/lib/差/‥ctime"), time);
    assert_eq!(kvkind::body(&library.get_one("/lib/差/.src")), valid.as_bytes());
}

#[test]
fn supplemental_languages_preserve_recovery_and_compilation_identity() {
    let directory = TempDirectory::new("supplemental_languages");
    let mut library = library(&directory);
    let original = "def 1(*int64 #x) -> (*int64 #y) { *y = _sub(*x, 1) }";
    let english = "def decrement(*int64 #x) -> (*int64 #y) { *y = 1(*x) }";
    let chinese = "def 减一(*int64 #数) -> (*int64 #结果) { *结果 = 1(*数) }";
    standard_library::compile(&mut library, Some(original), &[english]).unwrap();
    let creation = library.get_one("/lib/1/‥ctime");
    let recovery = library.get_one("/lib/decrement/‥crash_resume");
    assert!(!recovery.is_empty());
    standard_library::compile(&mut library, None, &[chinese]).unwrap();
    let translation = library.get_one("/lib/减一/‥ctime");
    assert_eq!(library.get_one("/lib/减一/‥crash_resume"), recovery);
    standard_library::compile(&mut library, Some(original), &[english, chinese]).unwrap();
    standard_library::compile(&mut library, None, &[chinese]).unwrap();
    assert_eq!(library.get_one("/lib/1/‥ctime"), creation);
    assert_eq!(library.get_one("/lib/减一/‥ctime"), translation);
    assert!(standard_library::compile(&mut library, None, &[chinese.replace("int64", "float64")]).is_err());
}

#[test]
fn numbers_belong_to_their_module_and_names_have_one_target() {
    let directory = TempDirectory::new("language_collision");
    let mut library = library(&directory);
    let first = "lib first/ { def 1(*int64 #x) -> (*int64 #y) { *y = *x } }";
    let second = first.replace("first/", "second/");
    let one = "lib 示例/ { def 原值(*int64 #数) -> (*int64 #结果) { *结果 = first/1(*数) } }";
    let two = one.replace("first/", "second/");
    assert_eq!(standard_library::module(one).unwrap(), "first");
    standard_library::compile(&mut library, Some(first), &[one]).unwrap();
    assert!(standard_library::compile(&mut library, Some(&second), &[&two]).is_err());
    assert!(library.get_one("/lib/second/1/.src").is_empty());
    standard_library::compile(&mut library, Some(&second), &[two.replace("示例/", "另一例/")]).unwrap();
    for name in ["first/1", "second/1", "示例/原值", "另一例/原值"] {
        code::checked_function(&library, name).unwrap();
    }
    let missing = format!("{first}\n{}", first.replace("def 1", "def 2"));
    assert!(standard_library::compile(&mut library, Some(&missing), &[one]).is_err());
}

#[test]
fn optional_keys_forward_unbound_without_dereferencing() {
    let directory = TempDirectory::new("language_optional");
    let mut library = library(&directory);
    let original = "def 1(optional *int64 #x) -> (*int64 #y) {
        if (isnullptr(x)) { *y = 7 } else { *y = *x }
    }";
    let valid = "def 取值(optional *int64 #数) -> (*int64 #结果) {
        if (isnullptr(数)) { *结果 = 1(_) } else { *结果 = 1(*数) }
    }";
    for invalid in [valid.replace("1(_)", "1(*数)"), valid.replace("1(_)", "2(_)"), valid.replace("1(*数)", "1(_)")] {
        assert!(standard_library::compile(&mut library, Some(original), &[invalid]).is_err());
    }
    standard_library::compile(&mut library, Some(original), &[valid]).unwrap();
    compile(&mut library, "def test() -> () { absent:int64 = 取值(_)\n present:int64 = 取值(9) }").unwrap();
}
