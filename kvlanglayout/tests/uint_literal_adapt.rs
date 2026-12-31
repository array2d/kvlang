use kvlanglayout::{compile, init_dirs, kvkind, Kv};

struct TempStore(String);

impl Drop for TempStore {
    fn drop(&mut self) {
        kvlanglayout::ffi::remove_test_store(&self.0);
    }
}

fn fresh_kv(tag: &str) -> (TempStore, Kv) {
    let dsn = kvlanglayout::ffi::test_dsn(&format!("uintlit_{tag}"));
    let store = TempStore(dsn.clone());
    kvlanglayout::ffi::remove_test_store(&dsn);

    let mut kv = Kv::conn(&dsn);
    init_dirs(&mut kv).unwrap();
    (store, kv)
}

fn slot_text(kv: &mut Kv, key: &str) -> String {
    kvkind::slot_text(kvkind::body(&kv.get_one(key)))
}

fn ops(kv: &mut Kv, func: &str) -> Vec<String> {
    let prefix = format!("/lib/{func}/.text/");
    let children = kv.list(&prefix, false, false);
    let mut out = Vec::new();
    for c in children {
        let t = c.trim_end_matches('/');
        if !t.starts_with("@[2]int32:") || !t.ends_with(",0") {
            continue;
        }
        out.push(slot_text(kv, &format!("{prefix}{c}")));
    }
    out
}

fn literal_kinds(kv: &mut Kv, func: &str) -> Vec<String> {
    let prefix = format!("/lib/{func}/.text/");
    let mut out = Vec::new();
    for c in kv.list(&prefix, false, false) {
        let t = c.trim_end_matches('/');
        if !t.starts_with("@[2]int32:") || !t.contains(",-") {
            continue;
        }
        let key = format!("{prefix}{c}");
        let lt = kv.langtype_of(&key);
        if !lt.is_empty() && lt != "rwkernel" {
            out.push(lt);
        }
    }
    out
}

fn write_kind(kv: &mut Kv, key: &str) -> String {
    let text = slot_text(kv, key);
    text.rsplit('\0').next().unwrap_or("").to_string()
}

#[test]
fn assignments_preserve_numeric_types_without_inserted_calls() {
    let (_store, mut kv) = fresh_kv("strict_assign");
    for statement in [
        "1 -> x:float64", "3.0 -> x:int64", "i -> x:float64", "i -> x:uint64",
        "i + 1 -> x:float64", "*p -> *out", "256 -> x:uint8", "-129 -> x:int8",
        "18446744073709551616 -> x:uint64", "1.0e400 -> x:float64",
    ] {
        let source = format!("def invalid(*int64 #p) -> (*float64 #out) {{\n1 -> i:int64\n{statement}\n}}");
        let error = compile(&mut kv, &source).unwrap_err();
        assert!(error.contains("3:") && error.contains("TypeError"), "{statement}: {error}");
    }
    compile(&mut kv, "def widths() -> () {\n-128 -> a:int8\n255 -> b:uint8\n1.25 -> c:float32\n18446744073709551615 -> d:uint64\n}").unwrap();
    for (row, kind, bytes) in [
        (1, "int8", vec![128]), (2, "uint8", vec![255]),
        (3, "float32", 1.25f32.to_le_bytes().to_vec()), (4, "uint64", u64::MAX.to_le_bytes().to_vec()),
    ] {
        let key = format!("/lib/widths/.text/@[2]int32:{row},-1");
        assert_eq!(kv.langtype_of(&key), kind);
        assert_eq!(kvkind::body(&kv.get_one(&key)), bytes);
        assert_eq!(slot_text(&mut kv, &format!("/lib/widths/.text/@[2]int32:{row},0")), "_copy");
    }
}

#[test]
fn cast_plus_literal_adapts_to_unsigned() {
    for src in [
        "def f() -> () {\n    uint64(5) + 1 -> r:uint64\n}\n",
        "def f() -> () {\n    1 + uint64(5) -> r:uint64\n}\n",
        "def f() -> () {\n    u:uint64 = 5\n    u + 1 -> r:uint64\n}\n",
    ] {
        let (_store, mut kv) = fresh_kv("cast");
        compile(&mut kv, src).unwrap();
        let os = ops(&mut kv, "f");
        assert!(
            os.iter().any(|o| o == "_add"),
            "应发语义算子 add：{os:?} src={src}"
        );
        assert!(
            literal_kinds(&mut kv, "f").contains(&"uint64".to_string()),
            "字面量操作数应按 uint64 落槽：src={src}"
        );
    }
}

#[test]
fn write_slot_kind_matches_specialized_op() {
    let (_store, mut kv) = fresh_kv("kind");
    compile(&mut kv, "def f() -> () {\n    uint64(5) + 1 -> r:uint64\n}\n").unwrap();
    let k = write_kind(&mut kv, "/lib/f/.text/@[2]int32:2,1");
    assert_eq!(k, "uint64", "写槽 kind 应为 uint64，实际 {k}");
}

#[test]
fn uint8_literal_boundary_fits_and_overflows() {
    let (_store, mut kv) = fresh_kv("bound");
    compile(
        &mut kv,
        "def f() -> () {\n    u:uint8 = 200\n    u + 255 -> r:uint8\n}\n",
    )
    .unwrap();
    assert!(
        literal_kinds(&mut kv, "f").contains(&"uint8".to_string()),
        "255 应按 uint8 落槽"
    );

    let error = compile(&mut kv, "def f() -> () {\n    u:uint8 = 200\n    u + 256 -> r:int64\n}\n").unwrap_err();
    assert!(error.contains("out of range for uint8"), "{error}");
}

#[test]
fn operators_reject_implicit_numeric_conversions() {
    let (_store, mut kv) = fresh_kv("strict");
    for (expression, reason) in [
        ("a + b", "expected uint64, got uint8"),
        ("a == -1", "out of range for uint64"),
        ("a + i", "expected uint64, got int64"),
        ("i + x", "expected int64, got float64"),
        ("x + 1", "cannot assign int64 to float64"),
        ("1 + 2.0", "cannot assign float64 to int64"),
        ("1.5 × i", "cannot assign float64 to int64"),
        ("a + 1.0", "cannot assign float64 to uint64"),
    ] {
        let output = if expression.contains("==") { "bool" } else { "float64" };
        let source = format!("def f(*int64 #n) -> () {{\na:uint64 = 5\nb:uint8 = 1\ni:int64 = *n\nx:float64 = 2.5\n{expression} -> r:{output}\n}}");
        let error = compile(&mut kv, &source).unwrap_err();
        assert!(error.contains("6:") && error.contains(reason), "{expression}: {error}");
    }
}

#[test]
fn member_operands_use_the_declared_value_kind() {
    let (_store, mut kv) = fresh_kv("member_kind");
    for (expression, reason) in [
        ("(*data)/counts/0 + *x", "expected int64, got float64"),
        ("(*data)/counts/{i} + *x", "expected int64, got float64"),
        ("*x < (*data)/counts/0", "expected float64, got int64"),
        ("(*data)/counts/0 + 2.5", "cannot assign float64 to int64"),
        ("(*data)/value + 256", "out of range for uint8"),
    ] {
        let source = format!("def Data/ {{ counts/:'int64'int64={{}}, value:uint8=1 }}\ndef f(*Data/ #data, *float64 #x) -> () {{\n    i:int64 = 0\n    {expression} -> r:{}\n}}",
            if expression.contains('<') { "bool" } else { "int64" });
        let error = compile(&mut kv, &source).unwrap_err();
        assert!(error.contains("4:") && error.contains(reason), "{expression}: {error}");
    }
}

#[test]
fn operators_encode_literals_at_the_concrete_operand_width() {
    let (_store, mut kv) = fresh_kv("operands");
    compile(&mut kv, "def f() -> () {\nu:uint64 = 5\nu == 1 -> r:bool\nx:float32 = 1.0\n2.0 + x -> y:float32\ni:int8 = 5\ni + 1 -> j:int8\n}").unwrap();
    for (slot, kind) in [("2,-2", "uint64"), ("4,-1", "float32"), ("6,-2", "int8")] {
        assert_eq!(kv.langtype_of(&format!("/lib/f/.text/@[2]int32:{slot}")), kind);
    }
}
