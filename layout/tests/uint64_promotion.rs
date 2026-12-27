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
        "kvlanglayout_uint64_{}_{}",
        tag,
        std::process::id()
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    TempDir(dir)
}

fn slot_text(kv: &mut Kv, key: &str) -> String {
    let v = kv.get_one(key);
    let b = kvkind::body(&v);
    String::from_utf8_lossy(&b[5.min(b.len())..]).into_owned()
}

fn integer_slot(kv: &mut Kv, key: &str) -> (String, u64) {
    let v = kv.get_one(key);
    let b = kvkind::body(&v).to_vec();
    let mut raw = [0u8; 8];
    let n = b.len().min(8);
    raw[..n].copy_from_slice(&b[..n]);
    (kv.langtype_of(key), u64::from_le_bytes(raw))
}

const LAYOUT_SRC: &str = "def _max(uint64 #left, int64 #right) -> (uint64 #result) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_max(uint64_t a, uint64_t b) { return a > b ? a : b; }\"# }\n\
    def test() -> () {\n\
    u:uint64 = 18446744073709551615\n\
    u > 1 -> gt:bool\n\
    _max(u, 1) -> big:uint64\n\
    u ÷ 2 -> half:uint64\n\
    e:uint64 = _max(u, 1)\n\
}\n";

#[test]
fn explicit_kernel_keeps_argument_types_independent_of_operator_promotion() {
    let dir = temp_dir("layout");
    let file = dir.join("p.kv");
    std::fs::write(&file, LAYOUT_SRC).unwrap();
    let db = format!("shm://{}", dir.join("db").display());
    let out = Command::new(bin()).arg(&file).arg(&db).output().unwrap();
    assert!(
        out.status.success(),
        "layout failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );

    let mut kv = Kv::conn(&db);
    init_dirs(&mut kv).unwrap();
    let prefix = "/lib/test/.text/";

    let mut opcodes = Vec::new();
    let mut literal_kinds = Vec::new();
    let mut write_kinds = Vec::new();
    for c in kv.list(prefix, false, false) {
        let name = c.trim_end_matches('/').to_string();
        if !name.starts_with("@[2]int32:") {
            continue;
        }
        let key = format!("{prefix}{name}");
        if name.ends_with(",0") {
            let text = slot_text(&mut kv, &key);
            if text != "_copy" && !text.is_empty() {
                opcodes.push(text);
            }
        } else if name.contains(",-") {
            let (kind, value) = integer_slot(&mut kv, &key);
            if !kind.is_empty() && kind != "rwkernel" {
                literal_kinds.push((kind, value));
            }
        } else {
            let text = slot_text(&mut kv, &key);
            if let Some((_, ty)) = text.rsplit_once('\0') {
                if !ty.is_empty() {
                    write_kinds.push(ty.to_string());
                }
            }
        }
    }

    for op in &opcodes {
        assert!(
            !op.contains('/'),
            "typed opcode 不应出现：{op:?}（全部：{opcodes:?}）"
        );
    }
    literal_kinds.sort_unstable();
    assert_eq!(
        literal_kinds,
        vec![
            ("int64".to_string(), 1),
            ("int64".to_string(), 1),
            ("uint64".to_string(), 1),
            ("uint64".to_string(), 2),
            ("uint64".to_string(), u64::MAX),
        ]
    );
    assert!(
        write_kinds.iter().any(|t| t == "uint64"),
        "max 的写槽应推断为 uint64：{write_kinds:?}"
    );
}
