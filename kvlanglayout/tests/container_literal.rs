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
        "kvlanglayout_container_literal_{}_{}",
        tag,
        std::process::id()
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    TempDir(dir)
}

fn layout(tag: &str, src: &str) -> (TempDir, Result<std::process::Output, String>) {
    let dir = temp_dir(tag);
    let file = dir.join("p.kv");
    std::fs::write(&file, src).unwrap();
    let db = format!("shm://{}", dir.join("db").display());
    let out = Command::new(bin()).arg(&file).arg(&db).output().unwrap();
    (dir, Ok(out))
}

fn body<'a>(wire: &'a [u8]) -> &'a [u8] {
    let len = u64::from_le_bytes(wire[0..8].try_into().unwrap()) as usize;
    &wire[16..16 + len]
}

fn opcode(kv: &mut Kv, dir: &str, instruction: usize) -> String {
    let wire = kv.get_one(&format!("{dir}/.text/@[2]int32:{instruction},0"));
    assert!(!wire.is_empty(), "{dir}/.text/@[2]int32:{instruction},0 不存在");
    kvkind::rwkernel_sig(&wire)
}

fn write_type(kv: &mut Kv, dir: &str, instruction: usize) -> String {
    let wire = kv.get_one(&format!("{dir}/.text/@[2]int32:{instruction},1"));
    assert!(!wire.is_empty(), "{dir}/.text/@[2]int32:{instruction},1 不存在");
    kvkind::write_slot_name(&wire).1
}

fn connect(dir: &TempDir) -> Kv {
    let mut kv = Kv::conn(&format!("shm://{}", dir.join("db").display()));
    init_dirs(&mut kv).unwrap();
    kv
}

#[test]
fn multiline_matrices_and_arguments_preserve_slots() {
    let (directory, result) = layout(
        "multiline",
        "def sample(*[2,2]float32 #matrix, *int64 #row) -> (*float32 #value) {
             *value = (*matrix)[*row,0]
         }
         def first(*int64 #row) -> (*float32 #value) {
             matrix:[2,2]float32 = [
                 1.0, 0.0,
                 0.0, 1.0
             ]
             sample(
                 matrix,
                 *row
             ) -> (*value)
         }",
    );
    let result = result.unwrap();
    assert!(result.status.success(), "{}", String::from_utf8_lossy(&result.stderr));
    let mut library = connect(&directory);
    assert_eq!(opcode(&mut library, "/lib/first", 1), "_copy");
    assert_eq!(write_type(&mut library, "/lib/first", 1), "[2,2]float32");
    assert_eq!(opcode(&mut library, "/lib/first", 2), "sample");
    assert_eq!(declared(&mut library, "/lib/first", 2), (2, 1));
}

#[test]
fn newline_does_not_supply_a_missing_argument() {
    let (_, result) = layout(
        "missing",
        "def test() -> () { _assert(true,\n) -> () }",
    );
    let result = result.unwrap();
    assert!(!result.status.success());
    assert!(String::from_utf8_lossy(&result.stderr).contains("缺少读表达式"));
}

#[test]
fn empty_map_literal_is_map_new_with_annotated_type() {
    let (dir, out) = layout(
        "empty",
        "lib p/ {\n\tdef f() -> () {\n\t\tm/:'[int64]'[]char/utf8 = {}\n\t}\n}\n",
    );
    let out = out.unwrap();
    assert!(
        out.status.success(),
        "layout failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let mut kv = connect(&dir);
    let dir_key = "/lib/p/f";
    assert_eq!(opcode(&mut kv, dir_key, 1), "map/_new");
    let (nr, nw) = declared(&mut kv, dir_key, 1);
    assert_eq!((nr, nw), (0, 1), "空 map 是零读参、一写参");
    assert_eq!(
        write_type(&mut kv, dir_key, 1),
        "'[int64]'[]char/utf8",
        "写槽类型必须来自声明处标注"
    );
}

#[test]
fn non_empty_map_literal_is_map_new() {
    let (dir, out) = layout(
        "nonempty",
        "lib p/ {\n\tdef f() -> () {\n\t\tm/:'int64'int64 = {1 2 3}\n\t}\n}\n",
    );
    assert!(out.unwrap().status.success());
    let mut kv = connect(&dir);
    assert_eq!(opcode(&mut kv, "/lib/p/f", 1), "map/_new");
    assert_eq!(declared(&mut kv, "/lib/p/f", 1), (0, 1));
}

#[test]
fn struct_literal_constructs_then_writes_typed_fields() {
    let (dir, out) = layout(
        "struct",
        "def Point/ {\n\tx:int64=0\n\ty:int64=0\n}\nlib p/ {\n\tdef f() -> () {\n\t\tq/:Point/ = {x=3 y=4}\n\t}\n}\n",
    );
    assert!(out.unwrap().status.success());
    let mut kv = connect(&dir);
    assert_eq!(opcode(&mut kv, "/lib/p/f", 1), "struct/_new");
    assert_eq!(declared(&mut kv, "/lib/p/f", 1), (0, 1));
    assert_eq!(write_type(&mut kv, "/lib/p/f", 1), "/lib/Point/");
    for (row, name) in [(2, "q/x"), (3, "q/y")] {
        assert_eq!(opcode(&mut kv, "/lib/p/f", row), "_copy");
        assert_eq!(declared(&mut kv, "/lib/p/f", row), (1, 1));
        let wire = kv.get_one(&format!("/lib/p/f/.text/@[2]int32:{row},1"));
        assert_eq!(&body(&wire)[5..], format!("{name}\0int64").as_bytes());
    }
}

#[test]
fn declared_structure_out_parameter_supplies_nested_field_types() {
    let (directory, result) = layout(
        "structure-parameter",
        "def Point/ { x:int64=0; y:int64=2 }
         def Box/ { point/:Point/={}; count/:'int64'int64={} }
         def fill(*int64 #x) -> (*Box/ #result) {
             *result/ = {point/={x=*x} count/={17 19}}
         }",
    );
    let result = result.unwrap();
    assert!(result.status.success(), "{}", String::from_utf8_lossy(&result.stderr));
    let mut library = connect(&directory);
    assert_eq!(opcode(&mut library, "/lib/fill", 1), "struct/_new");
    assert_eq!(write_type(&mut library, "/lib/fill", 1), "/lib/Box/");
    for row in 2..=4 {
        assert_eq!(opcode(&mut library, "/lib/fill", row), "_copy");
        assert_eq!(write_type(&mut library, "/lib/fill", row), "int64");
    }
    assert_eq!(opcode(&mut library, "/lib/fill", 5), "_return");
}

#[test]
fn unannotated_container_literal_is_rejected() {
    let (_dir, out) = layout(
        "noannot",
        "lib p/ {\n\tdef f() -> () {\n\t\tm = {}\n\t}\n}\n",
    );
    let out = out.unwrap();
    assert!(!out.status.success(), "无标注的容器字面量必须报错");
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(
        stderr.contains("needs a map langtype"),
        "错误消息要指认缺类型，实际：{stderr}"
    );
}

#[test]
fn no_literal_form_emits_obj() {
    for (tag, body) in [
        ("obj-empty", "m/:'[int64]'int64 = {}\n\t"),
        ("obj-nonempty", "m/:'int64'int64 = {1 2}\n\t"),
    ] {
        let src = format!("lib p/ {{\n\tdef f() -> () {{\n\t\t{body}}}\n}}\n");
        let (dir, out) = layout(tag, &src);
        let out = out.unwrap();
        assert!(
            out.status.success(),
            "{tag}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        let mut kv = connect(&dir);
        let mut instruction = 1;
        loop {
            let wire = kv.get_one(&format!("/lib/p/f/.text/@[2]int32:{instruction},0"));
            if wire.is_empty() {
                break;
            }
            assert_ne!(
                opcode(&mut kv, "/lib/p/f", instruction),
                "obj",
                "{tag}: 第 {instruction} 条指令仍在发 obj"
            );
            instruction += 1;
        }
    }
}

#[test]
fn signature_declaration_supplies_the_map_type() {
    let (dir, out) = layout(
        "sig",
        "def build() -> (*'[]char/utf8'int64 #m) {\n\t*m/ = {n=42; x=7}\n}\n",
    );
    let out = out.unwrap();
    assert!(
        out.status.success(),
        "具名 map 字面量是规格允许的：{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let mut kv = connect(&dir);
    assert_eq!(declared(&mut kv, "/lib/build", 1), (0, 1));
}

fn declared(kv: &mut Kv, dir: &str, instruction: usize) -> (usize, usize) {
    let wire = kv.get_one(&format!("{dir}/.text/@[2]int32:{instruction},0"));
    let body = body(&wire);
    (
        u16::from_le_bytes([body[0], body[1]]) as usize,
        u16::from_le_bytes([body[2], body[3]]) as usize,
    )
}
