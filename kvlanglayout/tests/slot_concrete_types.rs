pub mod support;

use kvlanglayout::{init_dirs, kvkind, Kv};
use std::path::PathBuf;
use std::process::Command;

struct TempDir(PathBuf);

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

impl TempDir {
    fn join<P: AsRef<std::path::Path>>(&self, p: P) -> PathBuf {
        self.0.join(p)
    }
}

fn bin() -> &'static str {
    env!("CARGO_BIN_EXE_kvlanglayout")
}

fn temp_dir(tag: &str) -> TempDir {
    let dir = std::env::temp_dir().join(format!(
        "kvlanglayout_slottypes_{}_{}",
        tag,
        std::process::id()
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    TempDir(dir)
}

fn slot_text(kv: &mut Kv, key: &str) -> String {
    kvkind::slot_text(kvkind::body(&kv.get_one(key)))
}

fn read_slot_type(kv: &mut Kv, key: &str) -> String {
    let text = slot_text(kv, key);
    match text.rsplit_once('\0') {
        Some((_, ty)) => ty.to_string(),
        None => kv.langtype_of(key),
    }
}

fn compile(tag: &str, src: &str) -> (TempDir, Kv) {
    let dir = temp_dir(tag);
    let file = dir.join("p.kv");
    std::fs::write(&file, src).unwrap();
    let db = format!("shm://{}", dir.join("db").display());
    let mut kv = Kv::conn(&db);
    init_dirs(&mut kv).unwrap();
    support::load_print(&mut kv);
    let out = Command::new(bin()).arg(&file).arg(&db).output().unwrap();
    assert!(
        out.status.success(),
        "layout failed ({tag}): {}",
        String::from_utf8_lossy(&out.stderr)
    );
    (dir, kv)
}

#[test]
fn numeric_arrays_show_shape_and_values() {
    fn display(kind: &str, bytes: &[u8]) -> String {
        let mut wire = vec![0; kvlanglayout::ffi::PREFIX];
        wire[..8].copy_from_slice(&(bytes.len() as u64).to_le_bytes());
        wire.extend_from_slice(bytes);
        kvkind::display(&wire, kind)
    }

    let values = [5i64, -6, 7].map(i64::to_le_bytes).concat();
    assert_eq!(display("[3]int64", &values), "[3]int64:[5,-6,7]");
    assert_eq!(display("int64", &values[..8]), "int64:5");
    let numbers = [1.5f64, -0.0, f64::INFINITY, f64::NAN].map(f64::to_le_bytes).concat();
    assert_eq!(display("[2,2]float64", &numbers), "[2,2]float64:[1.5,-0.0,inf,NaN]");
    assert_eq!(display("[0]int64", &[]), "[0]int64:[]");
    assert_eq!(display("[]uint8", &[0, 255]), "[]uint8:[0,255]");
    assert_eq!(display("[3]bool", &[1, 0, 1]), "[3]bool:[true,false,true]");
    assert_eq!(display("[]char/utf8", b"abc"), "char/utf8:abc");
    assert!(display("[4]int64", &values).starts_with("error:"));
    let large = display("[4096]uint8", &[9; 4096]);
    assert!(large.ends_with("…]") && large.len() < 220);
}

#[test]
fn member_arithmetic_keeps_temporary_types() {
    let (_dir, mut kv) = compile("member_arithmetic", r#"
def Box/ { counts/:'int64'int64={} }
def increase(*int64 #delta) -> (*Box/ #box) {
    (*box)/counts/0 = (*box)/counts/0 + *delta
}
def scale(*float64 #factor) -> (*'int64'float64 #values) {
    (*values)/1 = *factor × (*values)/1
}
"#);
    for (name, kind) in [("increase", "int64"), ("scale", "float64")] {
        let key = format!("/lib/{name}/.text/@[2]int32:");
        let output = slot_text(&mut kv, &format!("{key}1,1"));
        assert_eq!(output, slot_text(&mut kv, &format!("{key}2,-1")));
        assert_eq!(output.split_once('\0').map(|(_, ty)| ty), Some(kind));
    }
}

#[test]
fn functions_write_the_value_at_a_dynamic_key() {
    let (_dir, mut kv) = compile("dynamic_target", r#"
def square(*int64 #number) -> (*int64 #result) {
    *result = *number × *number
}
def fill(*int64 #number) -> (*'int64'int64 #destination) {
    i:int64 = 0
    (*destination)/{i} = square(*number)
}
"#);
    let pointer = slot_text(&mut kv, "/lib/fill/.text/@[2]int32:2,1");
    let (name, kind) = pointer.split_once('\0').unwrap();
    assert_eq!(kind, "*int64");
    assert_eq!(slot_text(&mut kv, "/lib/fill/.text/@[2]int32:3,1"), format!("*{name}\0int64"));
}

#[test]
fn map_parameter_presence_uses_member_pointer_type() {
    let (_directory, mut space) = compile("parameter_presence", r#"
def probe(*'int64'int64 #members, *int64 #key) -> (*bool #found) {
    index:int64 = *key
    *found = (*members)/{index} != None
}
"#);
    assert_eq!(read_slot_type(&mut space, "/lib/probe/.text/@[2]int32:2,1"), "*int64");
    assert_eq!(space.langtype_of("/lib/probe/.text/@[2]int32:3,-2"), "*int64");
}

#[test]
fn parameter_slots_remove_one_pointer_layer() {
    let (_dir, mut kv) = compile(
        "pointer_depth",
        "def pass(**int64 #source) -> (**int64 #target) {\n    *target = *source\n}\n",
    );
    for column in [-1, 1] {
        let slot = kv.get_one(&format!("/lib/pass/.param/@[2]int32:0,{column}"));
        assert_eq!(kvkind::def_param_full(&slot).unwrap().value_type(), "*int64");
        let key = format!("/lib/pass/.text/@[2]int32:1,{column}");
        assert_eq!(slot_text(&mut kv, &key), format!("*[0,{column}]\0*int64"));
    }
}

#[test]
fn mixed_precision_params_keep_their_own_types() {
    let (_dir, mut kv) = compile(
        "mixed",
        "lib p/ {\n\tdef f(*int64 #a, *float64 #b) -> (*float64 #r) {\n\t\t*r = _add(*a, *b)\n\t}\n}\n",
    );
    assert_eq!(read_slot_type(&mut kv, "/lib/p/f/.text/@[2]int32:1,-1"), "int64");
    assert_eq!(read_slot_type(&mut kv, "/lib/p/f/.text/@[2]int32:1,-2"), "float64");
}

#[test]
fn union_declaration_with_single_assignment_kind_is_narrowed() {
    let (_dir, mut kv) = compile(
        "narrow",
        "lib p/ {\n\tdef h() -> (*int64 #r) {\n\t\ty:int64|float64 = 1\n\t\t*r = y + 1\n\t}\n}\n",
    );
    assert_eq!(read_slot_type(&mut kv, "/lib/p/h/.text/@[2]int32:2,-1"), "int64");
    let (_dir2, mut kv2) = compile(
        "loop",
        "lib p/ {\n\tdef s(*int64 #n) -> () {\n\t\ttotal:int64|float64 = 0\n\t\ti:int64 = 0\n\t\twhile (i < *n) {\n\t\t\ttotal = total + i\n\t\t\ti = i + 1\n\t\t}\n\t}\n}\n",
    );
    assert_eq!(read_slot_type(&mut kv2, "/lib/p/s/.text/@[2]int32:7,-1"), "int64");
}

#[test]
fn unresolvable_union_is_preserved() {
    let (_dir2, mut kv2) = compile(
        "branch",
        "lib p/ {\n\tdef m(*bool #c) -> (*float64 #r) {\n\t\tx:int64|float64 = 1\n\t\tif (*c) {\n\t\t\tx = 2.5\n\t\t}\n\t\t*r = x + 1.0\n\t}\n}\n",
    );
    assert_eq!(read_slot_type(&mut kv2, "/lib/p/m/.text/@[2]int32:7,-1"), "int64|float64");
}

#[test]
fn narrowing_never_invents_a_kind_outside_the_union() {
    let (_dir, mut kv) = compile(
        "outside",
        "lib p/ {\n\tdef f() -> (*int8 #r) {\n\t\ty:int8|int16 = 1\n\t\t*r = y + int8(1)\n\t}\n}\n",
    );
    let ty = read_slot_type(&mut kv, "/lib/p/f/.text/@[2]int32:3,-1");
    assert!(
        ty == "int8|int16" || ty == "int8",
        "只允许并集成员，实际 {ty:?}"
    );
    assert!(!ty.contains("int64"), "不得把并集外的 int64 写上去：{ty:?}");
}

#[test]
fn none_preserves_the_pointer_type_of_static_and_dynamic_members() {
    let (_pointer_directory, mut pointers) = compile(
        "pointer_none",
        include_str!("../../tutorial/pending/16-runtimec-corpus/pointer/pointer_none.kv"),
    );
    let listing = kvlanglayout::printlib(&mut pointers, "/lib/test");
    assert!(listing.contains("p:*int64 = None"));
    assert!(listing.contains("_neq(p, None)"));
    for slot in ["@[2]int32:1,-1", "@[2]int32:2,-2", "@[2]int32:6,-2"] {
        let key = format!("/lib/test/.text/{slot}");
        assert_eq!(pointers.langtype_of(&key), "*int64");
        assert!(kvkind::body(&pointers.get_one(&key)).is_empty());
    }

    let (_dictionary_directory, mut dictionary) = compile(
        "dictionary_none",
        include_str!("../../tutorial/cpu/05-dict/literal.kv"),
    );
    assert_eq!(slot_text(&mut dictionary, "/lib/test/.text/@[2]int32:7,-2"), "h/z\0int64");
    assert_eq!(slot_text(&mut dictionary, "/lib/test/.text/@[2]int32:8,-1"), "h/x\0int64");
    assert_eq!(dictionary.langtype_of("/lib/test/.text/@[2]int32:8,-2"), "*int64");
}
