use kvlanglayout::{init_dirs, Kv};
use std::path::PathBuf;
use std::process::Command;

fn bin() -> &'static str {
    env!("CARGO_BIN_EXE_kvlanglayout")
}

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

fn temp_dir(tag: &str) -> TempDir {
    let dir = std::env::temp_dir().join(format!(
        "kvlanglayout_slotcounts_{}_{}",
        tag,
        std::process::id()
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    TempDir(dir)
}

fn compile(tag: &str, src: &str) -> (TempDir, Kv) {
    let dir = temp_dir(tag);
    let file = dir.join("p.kv");
    std::fs::write(&file, src).unwrap();
    let db = format!("shm://{}", dir.join("db").display());
    let out = Command::new(bin()).arg(&file).arg(&db).output().unwrap();
    assert!(
        out.status.success(),
        "layout failed ({tag}): {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let mut kv = Kv::conn(&db);
    init_dirs(&mut kv).unwrap();
    (dir, kv)
}

fn count_slots(kv: &mut Kv, dir: &str, instruction: usize) -> (usize, usize) {
    let mut reads = 0;
    let mut writes = 0;
    for child in kv.list(&format!("{dir}/.text/"), false, false) {
        let (row, col) = child.strip_prefix("@[2]int32:").unwrap().split_once(',').unwrap();
        let col = col.parse::<i32>().unwrap();
        if row.parse::<usize>().ok() != Some(instruction) || col == 0 {
            continue;
        }
        if col < 0 {
            reads += 1;
        } else {
            writes += 1;
        }
    }
    (reads, writes)
}

fn declared_counts(kv: &mut Kv, dir: &str, instruction: usize) -> (usize, usize) {
    let wire = kv.get_one(&format!("{dir}/.text/@[2]int32:{instruction},0"));
    assert!(wire.len() >= 21, "{dir}/.text/@[2]int32:{instruction},0 缺计数头");
    let body = &wire[16..];
    let nr = u16::from_le_bytes([body[0], body[1]]) as usize;
    let nw = u16::from_le_bytes([body[2], body[3]]) as usize;
    (nr, nw)
}

fn assert_counts_match(kv: &mut Kv, dir: &str, tag: &str) {
    let mut instruction = 1;
    loop {
        if kv.get_one(&format!("{dir}/.text/@[2]int32:{instruction},0")).is_empty() {
            break;
        }
        let (nr, nw) = declared_counts(kv, dir, instruction);
        let (reads, writes) = count_slots(kv, dir, instruction);
        assert_eq!(
            (reads, writes),
            (nr, nw),
            "{tag}: {dir}/.text/@[2]int32:{instruction},0 声明 nr={nr} nw={nw}，实际读槽 {reads} 个 / 写槽 {writes} 个"
        );
        instruction += 1;
    }
    assert!(instruction > 1, "{dir}/.text/ is empty");
}

#[test]
fn nested_struct_override_only_writes_the_given_leaf() {
    let (_dir, mut kv) = compile(
        "struct2",
        "def Shape/ { p/:Point/={} }\ndef Point/ { x:int64=0; y:int64=8 }\ndef f() -> () { q/:Shape/ = {p/=Point/ {x=3}} }",
    );
    assert_counts_match(&mut kv, "/lib/f", "nested struct");
    assert_eq!(declared_counts(&mut kv, "/lib/f", 1), (0, 1));
    assert_eq!(declared_counts(&mut kv, "/lib/f", 2), (1, 1));
    assert_eq!(slot_text(&mut kv, "/lib/f", 2, 0), "_copy");
    let write = kv.get_one("/lib/f/.text/@[2]int32:2,1");
    assert_eq!(&kvlanglayout::kvkind::body(&write)[5..], b"q/p/x\0int64");
    assert_eq!(slot_text(&mut kv, "/lib/f", 3, 0), "_return");
}

#[test]
fn struct_constructor_arity_is_independent_of_field_count() {
    let (_dir, mut kv) = compile(
        "struct6",
        "def Big/ {\n\ta:int64=0\n\tb:int64=0\n\tc:int64=0\n\td:int64=0\n\te:int64=0\n\tf:int64=0\n}\nlib p {\n\tdef g() -> () {\n\t\tq/:Big/ = {a=1 b=2 c=3 d=4 e=5 f=6}\n\t}\n}\n",
    );
    assert_counts_match(&mut kv, "/lib/p/g", "six-field struct");
    assert_eq!(declared_counts(&mut kv, "/lib/p/g", 1), (0, 1));
    for row in 2..=7 {
        assert_eq!(declared_counts(&mut kv, "/lib/p/g", row), (1, 1));
    }
}

#[test]
fn map_new_stays_two_reads_two_slots() {
    let (_dir, mut kv) = compile(
        "map2",
        "lib p {\n\tdef m() -> () {\n\t\ta/:'int64'int64 = {1 2}\n\t}\n}\n",
    );
    assert_counts_match(&mut kv, "/lib/p/m", "map/new");
    assert_eq!(declared_counts(&mut kv, "/lib/p/m", 1), (0, 1));
    assert_eq!(count_slots(&mut kv, "/lib/p/m", 1), (0, 1));
}

#[test]
fn the_check_detects_a_mismatch_when_one_is_introduced() {
    let (_dir, mut kv) = compile(
        "detect",
        "def Point/ {\n\tx:int64=0\n\ty:int64=0\n}\nlib p {\n\tdef f() -> () {\n\t\tq/:Point/ = {x=3 y=4}\n\t}\n}\n",
    );
    assert_eq!(count_slots(&mut kv, "/lib/p/f", 1), (0, 1));

    let key = "/lib/p/f/.text/@[2]int32:1,0";
    kv.patch_body_u16(key, 0, 3).unwrap();

    assert_eq!(declared_counts(&mut kv, "/lib/p/f", 1), (3, 1));
    assert_eq!(count_slots(&mut kv, "/lib/p/f", 1), (0, 1));
}

#[test]
fn numeric_op_after_member_read_uses_the_next_row() {
    let (_dir_a, mut kv_a) = compile(
        "numop-a",
        "def f() -> () {\n\toperand:int64 = 5\n\tq:int64 = operand % 2\n}\n",
    );
    let op_a = slot_text(&mut kv_a, "/lib/f", 2, 0);
    assert_eq!(op_a, "_mod", "A 形态：算子应已归一成 mod（实测 {op_a:?}）");

    let (_dir_b, mut kv_b) = compile(
        "numop-b",
        "def P/ {\n\tx:int64=0\n}\n\
         def f(*P/ #p) -> () {\n\tnv:int64 = (*p)/x\n\tq:int64 = nv % 2\n}\n",
    );
    let op_b = slot_text(&mut kv_b, "/lib/f", 2, 0);
    assert_eq!(op_b, "_mod", "B 形态：算子已归一成 mod（实测 {op_b:?}）");
}

fn slot_text(kv: &mut Kv, dir: &str, instruction: usize, column: i32) -> String {
    let wire = kv.get_one(&format!("{dir}/.text/@[2]int32:{instruction},{column}"));
    let text: String = wire
        .iter()
        .map(|byte| {
            if byte.is_ascii_graphic() || *byte == b' ' {
                *byte as char
            } else {
                ' '
            }
        })
        .collect();
    text.split_whitespace()
        .filter(|piece| *piece != "rwkernel" && *piece != "rwfunc")
        .collect::<Vec<_>>()
        .join(" ")
}

#[test]
fn optional_parameter_uses_its_numeric_column_without_dereferencing() {
    let source = "def bound(optional *int64 #value) -> (*bool #missing) { isnullptr(value) -> *missing }";
    let (_directory, library) = compile("optional_binding", source);
    let read = library.get_one("/lib/bound/.text/@[2]int32:1,-1");
    let write = library.get_one("/lib/bound/.text/@[2]int32:1,1");
    assert_eq!(kvlanglayout::kvkind::body(&read), &[255, 255, 255, 255, 8]);
    assert_eq!(kvlanglayout::kvkind::body(&write), b"\x01\0\0\0\x08*\0bool");
    assert_eq!(kvlanglayout::kvkind::rwkernel_sig(&read), "[0,-1]");
    assert_eq!(kvlanglayout::kvkind::rwkernel_sig(&write), "*[0,1]");
}

#[test]
fn structure_fields_use_parameter_coordinates_on_both_sides() {
    let source = "def Entry/ { score:int64=0 }
        def transfer(*Entry/ #source) -> (*Entry/ #target) {
            (*source)/score -> (*target)/score
        }";
    let (_directory, library) = compile("structure_fields", source);
    for column in [-1i32, 1] {
        let wire = library.get_one(&format!("/lib/transfer/.text/@[2]int32:1,{column}"));
        let body = kvlanglayout::kvkind::body(&wire);
        assert_eq!(&body[..4], &column.to_le_bytes());
        assert_eq!(&body[4..], b"\x08*/score\0int64");
        assert_eq!(kvlanglayout::kvkind::slot_text(body), format!("*[0,{column}]/score\0int64"));
    }
}

#[test]
fn layout_keeps_each_map_resolution_in_source_order() {
    let source = "def lookup() -> () {
        h/:'int64'int64 = {}
        1 -> key:int64
        if (h/{key} != None) {
            h/{key} -> value:int64
        }
    }";
    let (_directory, mut library) = compile("map_paths", source);
    let operations: Vec<_> = (1..)
        .map(|row| slot_text(&mut library, "/lib/lookup", row, 0))
        .take_while(|operation| !operation.is_empty())
        .filter(|operation| matches!(operation.as_str(), "kvlang/_resolvekey" | "_branch"))
        .collect();
    assert_eq!(operations, ["kvlang/_resolvekey", "_branch", "kvlang/_resolvekey"]);
}
