pub mod support;

use std::collections::BTreeMap;
use std::sync::atomic::{AtomicUsize, Ordering};

use kvlanglayout::{compile, init_dirs, kvkind, parser, vet, Kv};

static SEQ: AtomicUsize = AtomicUsize::new(0);

struct Store {
    kv: Kv,
    dir: String,
}

impl Drop for Store {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.dir);
    }
}

fn store() -> Store {
    let dir = format!(
        "/tmp/kvlanglayout_robust_{}_{}",
        std::process::id(),
        SEQ.fetch_add(1, Ordering::SeqCst)
    );
    let _ = std::fs::remove_dir_all(&dir);
    let mut kv = Kv::conn(&format!("shm://{dir}"));
    init_dirs(&mut kv).unwrap();
    support::load_print(&mut kv);
    Store { kv, dir }
}

fn errors(src: &str) -> Vec<(i32, i32, String)> {
    let (_, d) = parser::parse_code(src).unwrap();
    d.into_iter()
        .filter(|d| !d.warn && !d.info)
        .map(|d| (d.pos.line, d.pos.col, d.message))
        .collect()
}

fn has_error_at(src: &str, line: i32, col: i32, needle: &str) -> bool {
    errors(src)
        .iter()
        .any(|(l, c, m)| *l == line && *c == col && m.contains(needle))
}

fn body(data: &[u8]) -> Vec<u8> {
    kvkind::body(data).to_vec()
}

fn slot(kv: &mut Kv, key: &str) -> String {
    let v = kv.get_one(key);
    let lt = kv.langtype_of(key);
    if kvkind::kind(&v, &lt) == "int64" {
        return kvkind::display(&v, &lt)
            .rsplit(':')
            .next()
            .unwrap_or("")
            .to_string();
    }
    kvkind::rwkernel_sig(&v)
}

fn plane(kv: &mut Kv, func: &str) -> BTreeMap<i32, (String, Vec<String>)> {
    let mut out = BTreeMap::new();
    for row in 1.. {
        let op_key = format!("/lib/{func}/.text/@[2]int32:{row},0");
        if kv.get_one(&op_key).is_empty() {
            break;
        }
        let op = slot(kv, &op_key);
        let mut reads = Vec::new();
        for j in 1.. {
            let k = format!("/lib/{func}/.text/@[2]int32:{row},-{j}");
            if kv.get_one(&k).is_empty() {
                break;
            }
            reads.push(slot(kv, &k));
        }
        out.insert(row, (op, reads));
    }
    out
}

#[test]
fn break_continue_outside_loop_is_positioned_error() {
    let src = "def test() -> () {\n\tprintln(\"before\") -> ()\n\tbreak\n}\n";
    assert!(
        has_error_at(src, 3, 2, "break outside loop"),
        "{:?}",
        errors(src)
    );
    let src2 = "lib p/ {\n\tcontinue\n}\n";
    assert!(
        has_error_at(src2, 2, 2, "continue outside loop"),
        "{:?}",
        errors(src2)
    );
    assert!(vet(src).is_err());
    let mut s = store();
    assert!(compile(&mut s.kv, src).is_err());
    assert!(
        s.kv.get_one("/lib/test/.text/@[2]int32:0,0").is_empty(),
        "rejected program must not be written"
    );
    let ok = "def t(*int64 #n) -> () {\n\ti:int64 = 0\n\twhile (i < *n) {\n\t\tif (i == 2) { break }\n\t\ti = i + 1\n\t}\n}\n";
    assert!(errors(ok).is_empty(), "{:?}", errors(ok));
    assert!(vet(ok).is_ok());
}

#[test]
fn user_label_errors_are_positioned() {
    let src = "def f() -> () {\n\tL: {\n\t\treturn\n\t}\n\tL: {\n\t\treturn\n\t}\n\t_goto(M) -> ()\n\t_branch(1, L) -> ()\n}\n";
    assert!(
        has_error_at(src, 5, 2, "duplicate block label \"L\""),
        "{:?}",
        errors(src)
    );
    assert!(
        has_error_at(src, 8, 2, "unknown label \"M\""),
        "{:?}",
        errors(src)
    );
    assert!(has_error_at(src, 9, 2, "_branch expects 3"), "{:?}", errors(src));
    assert!(vet(src).is_err());
    let other =
        "def a() -> () {\n\tL: {\n\t\treturn\n\t}\n}\ndef b() -> () {\n\t_goto(L) -> ()\n}\n";
    assert!(
        has_error_at(other, 7, 2, "unknown label \"L\""),
        "{:?}",
        errors(other)
    );
}

#[test]
fn named_blocks_inherit_the_function_exit_only_at_the_end() {
    let mut library = store();
    let source = "
        def tail() -> () { last: { value:int64 = 1 } }
        def nested() -> () { outer: { inner: {} } }
        def explicit() -> () { last: { return } }
        def repeat() -> () { _goto(again) -> ()
 again: { _goto(again) -> () } }
        def middle() -> () { first: { value:int64 = 1 }
 value = 2 }
        def conditional(*int64 #input) -> (*int64 #output) {
            value:int64 = 0
            first: { if (*input > 0) { value = 1 } }
            *output = value + 2
        }
    ";
    compile(&mut library.kv, source).unwrap();
    for (name, expected) in [
        ("tail", &["_goto", "_copy", "_return"][..]),
        ("nested", &["_goto", "_goto", "_return"]),
        ("explicit", &["_goto", "_return"]),
        ("repeat", &["_goto", "_goto"]),
        ("middle", &["_goto", "_copy", "_copy", "_return"]),
    ] {
        let instructions = plane(&mut library.kv, name);
        let operations: Vec<_> = instructions.values().map(|(name, _)| name.as_str()).collect();
        assert_eq!(operations, expected, "{name}");
    }
    let conditional = plane(&mut library.kv, "conditional");
    let mut tail = conditional.values().rev().map(|(operation, _)| operation.as_str());
    assert_eq!(tail.next(), Some("_return"));
    assert_eq!(tail.next(), Some("_add"));
}

#[test]
fn targeted_label_is_entered_by_fallthrough() {
    let top = "def f(*int64 #c) -> (*int64 #r) {\n\tif (*c == 1) {\n\t\t_goto(L) -> ()\n\t}\n\t*r = 1\n\tL: {\n\t\t*r = *r + 10\n\t\treturn\n\t}\n}\n";
    assert!(vet(top).is_ok());
    let mut s = store();
    compile(&mut s.kv, top).unwrap();
    let lb = body(&s.kv.get_one("/lib/f/‥labels/L"));
    let l = i64::from_le_bytes(lb[..8].try_into().unwrap()).to_string();
    let p = plane(&mut s.kv, "f");
    let (row, _) = p
        .iter()
        .find(|(_, (op, reads))| op == "_copy" && reads == &vec!["1".to_string()])
        .expect("`r = 1` missing");
    let next = &p[&(row + 1)];
    assert_eq!(next.0, "_goto", "after `r = 1` must fall into L: {p:?}");
    assert_eq!(next.1, vec![l], "goto target must be L's irseq");
}

#[test]
fn vet_rejects_what_compile_rejects() {
    let bad = [
        "def f() -> () {\n\tx:int8 = 300\n}\n",
        "def f(*int64 #a) -> () {\n\tx:int8 = 300\n}\n",
        "def P/ {\n\tx:int8=300\n}\n",
        "def P/ {\n\tx:int64=\"a\"\n}\n",
    ];
    for src in bad {
        assert!(vet(src).is_err(), "vet accepted:\n{src}");
        let mut s = store();
        assert!(compile(&mut s.kv, src).is_err(), "compile accepted:\n{src}");
    }
    let good = "def f(*int64 #a) -> (*int64 #r) {\n\t_add(*a, 1) -> (*r)\n}\n";
    assert!(vet(good).is_ok());
    let mut s = store();
    compile(&mut s.kv, good).unwrap();
}

#[test]
fn ndarray_and_map_use_independent_keys_and_iteration() {
    let source = "def total() -> (*int64 #result) {
        data:[3]int64 = [10, 20, 30]
        data/:'[int64]'int64 = {}
        data/5 = 99
        sum:int64 = 0
        for (number in data) { sum = sum + number }
        for (member in data/) { sum = sum + member }
        *result = sum
    }";
    let mut library = store();
    compile(&mut library.kv, source).unwrap();
    let steps = plane(&mut library.kv, "total");
    for operation in ["ndarray/_fill", "ndarray/_numel", "ndarray/_at", "map/_new", "kvspace/_listlen", "kvspace/_listat"] {
        assert_eq!(steps.values().filter(|(name, _)| name == operation).count(), 1, "{operation}: {steps:?}");
    }
}

#[test]
fn utf32_iteration_reads_code_points() {
    let mut library = store();
    for source in [
        include_str!("../../rwkernel/ndarray/_at.c"),
        include_str!("../../rwkernel/string/_len.c"),
        include_str!("../../rwkernel/string/_char.c"),
        include_str!("../../rwkernel/string/_ord.c"),
    ] {
        support::declare(&mut library.kv, source.lines().next().unwrap().strip_prefix("// ").unwrap());
    }
    let source = r#"def letters(*[]char/utf32 #text) -> () {
        for (character in *text) { println(string/_ord(character)) -> () }
        for (character in "A🦉") { println(string/_ord(character)) -> () }
        fixed:[2]char/utf32 = "A🦉"
        for (character in fixed) { println(string/_ord(character)) -> () }
        println(string/_ord(fixed[1])) -> ()
        words/:'[int64]'[]char/utf32 = {"Hello"}
        for (word in words/) {
            for (character in word) { println(string/_ord(character)) -> () }
        }
    }"#;
    compile(&mut library.kv, source).unwrap();
    let steps = plane(&mut library.kv, "letters");
    for (operation, count) in [("string/_len", 4), ("string/_char", 5), ("string/_ord", 5)] {
        assert_eq!(steps.values().filter(|(name, _)| name == operation).count(), count, "{operation}: {steps:?}");
    }
    assert!(compile(&mut library.kv, r#"def wrong() -> () { println(ndarray/_at("text", 0)) -> () }"#).is_err());
    let undeclared = r#"def before() -> () {
        character = 32
        for (character in "abc") { println(string/_ord(character)) -> () }
    }"#;
    assert!(compile(&mut library.kv, undeclared).unwrap_err().contains("未声明类型"));
    let encoded = r#"def encoded(*[]char/utf8 #text) -> () {
        for (letter in *text) { println(string/_ord(letter)) -> () }
    }"#;
    assert!(compile(&mut library.kv, encoded).unwrap_err().contains("cannot pass []char/utf8 to []char/utf32"));
}

#[test]
fn array_coordinates_use_expressions_on_both_sides() {
    let source = "def fill(*int64 #width) -> (*[8]int64 #output) {
        offsets:[2]int64 = [1, 2]
        row:int64 = 1
        (*output)[row × *width + 2] = 41
        (*output)[row × *width + offsets[0]] = (*output)[row × *width + 2] + 1
    }
    def scatter(*int64 #row, *int64 #column) -> (*[2,4]int64 #matrix) {
        (*matrix)[*row - 1, *column + 1] = 55
    }";
    let formatted = kvlanglayout::format(source).unwrap();
    assert!(formatted.contains("(*output)[row × *width + 2] = 41"), "{formatted}");
    assert!(formatted.contains("(*output)[row × *width + offsets[0]] = (*output)[row × *width + 2] + 1"));
    assert_eq!(kvlanglayout::format(&formatted).unwrap(), formatted);
    let mut library = store();
    compile(&mut library.kv, source).unwrap();
    let fill = plane(&mut library.kv, "fill");
    let scatter = plane(&mut library.kv, "scatter");
    let operations = fill.values().map(|(name, _)| name.as_str()).collect::<Vec<_>>();
    assert_eq!(operations.iter().filter(|&&op| op == "ndarray/_set").count(), 2);
    assert_eq!(operations.iter().filter(|&&op| op == "ndarray/_at").count(), 2);
    assert_eq!(scatter[&1].0, "_sub");
    assert_eq!(scatter[&2].0, "_add");
    assert_eq!(scatter[&3].0, "ndarray/_set");
    for row in 1..=2 {
        let result = slot(&mut library.kv, &format!("/lib/scatter/.text/@[2]int32:{row},1"));
        assert_eq!(scatter[&3].1[row - 1], result);
    }
    compile(&mut library.kv, &formatted).unwrap();
    assert_eq!(plane(&mut library.kv, "fill"), fill);
    assert_eq!(plane(&mut library.kv, "scatter"), scatter);
    for invalid in ["1.5", "true", "row,", "row 1", "", "row +"] {
        let source = source.replacen("row × *width + 2", invalid, 1);
        assert!(compile(&mut library.kv, &source).is_err(), "{source}");
        assert_eq!(plane(&mut library.kv, "fill"), fill);
    }
}

#[test]
fn malformed_write_slots_are_errors_not_panics() {
    for (src, line, col, needle) in [
        (
            "def f() -> () {\n\ta[ = 4\n}\n",
            2,
            5,
            "unterminated `[`",
        ),
        (
            "def f() -> () {\n\ti = 1\n\t\"/tmp/s\"/{i+1} = 2\n}\n",
            3,
            13,
            "expected RBRACE",
        ),
        (
            "def f() -> () {\n\tm/{} = 3\n}\n",
            2,
            5,
            "expected a single path segment",
        ),
        (
            "def f() -> () {\n\tk = 1\n\tz = m/{(k)}\n}\n",
            3,
            9,
            "expected a single path segment",
        ),
    ] {
        assert!(
            has_error_at(src, line, col, needle),
            "{src:?}: {:?}",
            errors(src)
        );
        assert!(vet(src).is_err());
    }
    let a = "lib example/ {\n\t/tmp/s/:'[int64]'int64 = {}\n\t\"/tmp/s\"/{0} = 1\n}\n";
    let b = "lib example/ {\n\t/tmp/s/:'[int64]'int64 = {}\n\t\"/tmp/s\"/0 = 1\n}\n";
    let (mut sa, mut sb) = (store(), store());
    compile(&mut sa.kv, a).unwrap();
    compile(&mut sb.kv, b).unwrap();
    assert_eq!(slot(&mut sa.kv, "/lib/example/init/.text/@[2]int32:2,1"), "/tmp/s/0");
    assert_eq!(plane(&mut sa.kv, "example/init"), plane(&mut sb.kv, "example/init"));
}

#[test]
fn non_expression_in_list_does_not_hang() {
    for src in [
        "def t() -> () {\n\tprintln(q=1)\n}\n",
        "def t() -> () {\n\tx = f(a = 1)\n}\n",
        "def t() -> () {\n\tx = json/to(a = 1)\n}\n",
        "def t() -> () {\n\tx = [1, =]\n}\n",
        "def t() -> () {\n\tx = a[=]\n}\n",
    ] {
        let (tx, rx) = std::sync::mpsc::channel();
        let owned = src.to_string();
        std::thread::spawn(move || {
            let _ = tx.send(vet(&owned).is_err());
        });
        let rejected = rx
            .recv_timeout(std::time::Duration::from_secs(10))
            .unwrap_or_else(|_| panic!("vet hung on {src:?}"));
        assert!(rejected, "{src:?}");
    }
}

#[test]
fn struct_defaults_preserve_typed_paths_and_element_bytes() {
    let mut library = store();
    let kv = &mut library.kv;
    let source = r#"def Point/ {
    pointer:*int64="/data/@int64:65"
    root:*map="/"
    absent:*int64=None
    pair:[2]int64=[4,5]
    narrow:[2,2]int16=[1,-2,3,-4]
    ones:[3]uint8=[1 ...]
    projection:[28,4096,32,34]uint8
    cleared:[1]uint32=[]
    flags:[2]bool=[true,false]
    chinese:[]char/utf32="汉"
    scalar:int64=7
}"#;
    compile(kv, source).unwrap();
    for (field, expected) in [
        ("pointer", kvlanglayout::ffi::binary_path("/data/@int64:65").unwrap()),
        ("root", kvlanglayout::ffi::binary_path("/").unwrap()),
        ("absent", vec![]),
        ("pair", [4i64, 5].into_iter().flat_map(i64::to_le_bytes).collect()),
        ("narrow", [1i16, -2, 3, -4].into_iter().flat_map(i16::to_le_bytes).collect()),
        ("ones", vec![1; 3]),
        ("projection", vec![]),
        ("cleared", vec![0; 4]),
        ("flags", vec![1, 0]),
        ("chinese", ('汉' as u32).to_le_bytes().to_vec()),
        ("scalar", 7i64.to_le_bytes().to_vec()),
    ] {
        let value = kv.get_one(&format!("/lib/Point/{field}"));
        assert!(!value.is_empty(), "{field}");
        assert_eq!(body(&value), expected, "{field}");
    }
    assert_eq!(kv.langtype_of("/lib/Point/projection"), "[28,4096,32,34]uint8");
    assert_eq!(kv.langtype_of("/lib/Point/narrow"), "[2,2]int16");
    let before = kv.get_one("/lib/Point/pair");
    for invalid in [
        "*int64=/data/x", "*int64=\"relative\"", "*int64=\"/@int64:bad\"", "*int64=\"None\"",
        "[2]int64=[1]", "[2]uint8=[0,256]", "[2]int64=[4,other]", "[2]int64=[4,1.5]",
        "[2]bool=[true,2]", "[]char/ascii=\"汉\"", "[2]Point=[1,2]", "float16=1",
        "int64=9223372036854775808", "uint64=18446744073709551616",
    ] {
        let bad = format!("def Point/ {{\nfield:{invalid}\n}}\n");
        assert!(vet(&bad).is_err(), "{invalid}");
        assert!(compile(kv, &bad).is_err(), "{invalid}");
        assert_eq!(kv.get_one("/lib/Point/pair"), before, "{invalid}");
    }
}

#[test]
fn field_defaults_preserve_numeric_categories() {
    let mut s = store();
    assert!(compile(&mut s.kv, "def P/ {\n\tx:int64=3.0\n}\n").is_err());
    assert!(compile(&mut s.kv, "def P/ {\n\tx:float64=3\n}\n").is_err());
    compile(&mut s.kv, "def P/ {\n\tx:int64=3\n\ty:uint8=255\n}\n").unwrap();
    assert_eq!(
        kvkind::display(&s.kv.get_one("/lib/P/x"), "int64")
            .rsplit(':')
            .next(),
        Some("3")
    );
    let y = s.kv.get_one("/lib/P/y");
    assert_eq!(body(&y), vec![255u8]);
}

#[test]
fn failed_compile_keeps_previous_function_intact() {
    let mut s = store();
    compile(&mut s.kv, "def g() -> () {\n\tprintln(1) -> ()\n}\n").unwrap();
    let before = s.kv.get_one("/lib/g/.text/@[2]int32:1,0");
    assert!(!before.is_empty());
    let err = compile(&mut s.kv, "def g() -> () {\n\tx:int8 = 300\n}\n").unwrap_err();
    assert!(err.contains("refusing to load"), "{err}");
    assert_eq!(
        s.kv.get_one("/lib/g/.text/@[2]int32:1,0"),
        before,
        "old body must survive a failed re-layout"
    );
    let src = slot(&mut s.kv, "/lib/g/.src");
    assert!(src.contains("println"), "old .src must survive: {src:?}");
    let err = compile(
        &mut s.kv,
        "def h(*int64 #a) -> () {\n\tx:int8 = 300\n}\n",
    )
    .unwrap_err();
    assert!(err.contains("refusing to load"), "{err}");
    assert!(
        s.kv.get_one("/lib/h/.text/@[2]int32:0,0").is_empty(),
        "no half-written signature"
    );
    assert!(s.kv.get_one("/lib/h/.src").is_empty());
    let err = compile(
        &mut s.kv,
        "def g() -> () {\n\tprintln(2) -> ()\n}\ndef h() -> () {\n\tx:int8 = 300\n}\n",
    )
    .unwrap_err();
    assert!(err.contains("refusing to load"), "{err}");
    assert_eq!(
        s.kv.get_one("/lib/g/.text/@[2]int32:1,0"),
        before,
        "earlier function must not be written either"
    );
}

#[test]
fn cli_reports_errors_without_panicking() {
    let dir = std::env::temp_dir().join(format!("kvlanglayout_robust_cli_{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let f = dir.join("brk.kv");
    std::fs::write(
        &f,
        "def test() -> () {\n\tprintln(\"before\") -> ()\n\tbreak\n}\n",
    )
    .unwrap();
    let bin = env!("CARGO_BIN_EXE_kvlanglayout");
    let dsn = format!("shm://{}", dir.join("db").display());
    for args in [
        vec!["vet".to_string(), f.display().to_string()],
        vec![f.display().to_string(), dsn.clone()],
        vec![
            "printlib".to_string(),
            f.display().to_string(),
            "/lib".to_string(),
            dsn.clone(),
        ],
    ] {
        let out = std::process::Command::new(bin)
            .args(&args)
            .output()
            .unwrap();
        let err = String::from_utf8_lossy(&out.stderr);
        assert_eq!(out.status.code(), Some(1), "{args:?}: {err}");
        assert!(err.contains("3:2: break outside loop"), "{args:?}: {err}");
        assert!(!err.contains("panicked"), "{args:?}: {err}");
    }
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn truncated_corpus_never_panics() {
    let root = concat!(env!("CARGO_MANIFEST_DIR"), "/../tutorial");
    let mut files = Vec::new();
    let mut stack = vec![std::path::PathBuf::from(root)];
    while let Some(d) = stack.pop() {
        for e in std::fs::read_dir(&d).unwrap() {
            let p = e.unwrap().path();
            if p.is_dir() {
                stack.push(p);
            } else if p.extension().is_some_and(|x| x == "kv") {
                files.push(p);
            }
        }
    }
    files.sort();
    let prev = std::panic::take_hook();
    std::panic::set_hook(Box::new(|_| {}));
    let mut bad = Vec::new();
    for f in &files {
        let src = std::fs::read_to_string(f).unwrap();
        let step = (src.len() / 12).max(1);
        for cut in (step..src.len()).step_by(step) {
            if !src.is_char_boundary(cut) {
                continue;
            }
            let s = &src[..cut];
            if std::panic::catch_unwind(|| {
                let _ = vet(s);
                let _ = kvlanglayout::format(s);
            })
            .is_err()
            {
                bad.push(format!("{}@{cut}", f.display()));
            }
        }
    }
    std::panic::set_hook(prev);
    assert!(bad.is_empty(), "panicked on: {bad:?}");
}

#[test]
fn format_round_trips_member_reads_and_empty_kindexp() {
    let src = "def f(*int64 #a, *int64 #n, *[]char/utf8 #base/*) -> (*int64 #r) {\n\tm/:'[]char/utf8'int64 = {}\n\tk:[]char/utf8 = \"x\"\n\tm/x = 1\n\tv1:int64 = m/x\n\tv2:int64 = m/{k}\n\tv3:int64 = (*base)/{*n}\n\tv4:int64 = (*base)/0\n\tv5:int64 = m/\"a b\"\n\tv6:int64 = m/\"if\"\n\t*r = v1 + m/x\n}\n";
    let once = kvlanglayout::format(src).unwrap();
    assert!(
        !once.contains("=("),
        "member read rendered as a call:\n{once}"
    );
    assert!(once.contains("f(*int64 #a, *int64 #n, *[]char/utf8 #base/*)"), "{once}");
    assert!(
        errors(&once).is_empty(),
        "formatted output must parse:\n{once}\n{:?}",
        errors(&once)
    );
    assert_eq!(
        kvlanglayout::format(&once).unwrap(),
        once,
        "format must be idempotent"
    );
    let (mut a, mut b) = (store(), store());
    compile(&mut a.kv, src).unwrap();
    compile(&mut b.kv, &once).unwrap();
    assert_eq!(plane(&mut a.kv, "f"), plane(&mut b.kv, "f"));
}

#[test]
fn dereference_requires_a_proven_target() {
    for source in [
        "def t(*int64 #a) -> () {\n\tx:int64 = *(*a + 1)\n}\n",
        "def f(*int64 #a) -> (*int64 #r) { *r = *a }\ndef t(*int64 #a) -> () {\n\tx:int64 = *f(*a)\n}\n",
    ] {
        assert!(vet(source).unwrap_err().contains("动态路径"));
        assert!(compile(&mut store().kv, source).is_err());
    }
}

#[test]
fn rwfunc_signature_rejects_union_but_rwkernel_declaration_keeps_it() {
    let single = "def f(*int64 #a) -> (*int64 #r) {\n\t*r = *a\n}\n";
    assert!(
        errors(single)
            .iter()
            .all(|(_, _, m)| !m.contains("single type")),
        "{:?}",
        errors(single)
    );

    let param_union = "def f(*int64|float64 #a) -> (*int64 #r) {\n\t*r = *a\n}\n";
    assert!(
        errors(param_union)
            .iter()
            .any(|(_, _, m)| m.contains("rwfunc parameter must be a single type")),
        "{:?}",
        errors(param_union)
    );

    let return_union = "def f(*int64 #a) -> (*int64|float64 #r) {\n\t*r = *a\n}\n";
    assert!(
        errors(return_union)
            .iter()
            .any(|(_, _, m)| m.contains("rwfunc return type must be a single type")),
        "{:?}",
        errors(return_union)
    );

    kvlanglayout::parser::parse_rwkernel_declaration(
        "def demo/_pick(int64|float64 #a) -> (int64|float64 #r)",
    ).unwrap();
}

#[test]
fn variadic_parameter_accepts_any_arity() {
    for arity in [0usize, 1, 4] {
        let args = vec!["1"; arity].join(", ");
        let src =
            format!("def f(*int64... #x) -> () {{\n}}\ndef g() -> () {{\n\tf({args}) -> ()\n}}\n");
        assert!(vet(&src).is_ok(), "arity {arity}: {:?}", errors(&src));
    }
}

#[test]
fn variadic_parameter_still_checks_type() {
    let bad = "def f(*[]char/utf32... #s) -> () {\n}\ndef g() -> () {\n\tf(1, 2) -> ()\n}\n";
    assert!(vet(bad).is_err(), "变参位把 int64 当字符串收了");

    let ok =
        "def f(*[]char/utf32... #s) -> () {\n}\ndef g() -> () {\n\tf(\"a\", \"b\", \"c\") -> ()\n}\n";
    assert!(vet(ok).is_ok(), "{:?}", errors(ok));
}

#[test]
fn variadic_marker_must_be_last() {
    let src = "def f(*int64... #a, *int64 #b) -> () {\n}\n";
    assert!(
        !errors(src).is_empty(),
        "非末位的 `...` 应被拒绝，实际无诊断"
    );
}
