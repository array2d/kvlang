//! Control-flow after lower: one [irseq,j] plane, goto/br to int64, no scope keys.
use std::collections::{BTreeMap, HashMap};

use kvlanglayout::{compile, init_dirs, kvkind, Kv};

/// 读 tutorial 语料：找不到就红并指名，不静默跳过。
fn read_tutorial(path: &str) -> String {
    std::fs::read_to_string(path)
        .unwrap_or_else(|e| panic!("读不到语料 {path:?}（tutorial 分组可能变了）: {e}"))
}

fn body(data: &[u8]) -> &[u8] {
    kvkind::body(data)
}

fn sig(data: &[u8]) -> String {
    let b = body(data);
    String::from_utf8_lossy(&b[5.min(b.len())..]).into_owned()
}

fn slot_text(data: &[u8], lt: &str) -> String {
    let k = kvkind::kind(data, lt);
    if k == "int64" || k == "bool" || k == "float64" {
        kvkind::display(data, lt)
            .rsplit(':')
            .next()
            .unwrap_or("")
            .to_string()
    } else {
        sig(data)
    }
}

/// 测试用 store：离开作用域时删掉目录（含 panic 展开）。
///
/// `Kv` 持有 store 句柄，不 drop 就删不掉目录；而用例结束时 `kv` 通常还在作用域里。
/// 这个守卫让删除发生在 `Kv` 之后（声明顺序 -> drop 顺序相反）。
struct TempStore {
    dir: String,
}

impl Drop for TempStore {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.dir);
    }
}

fn fresh_kv() -> (TempStore, Kv) {
    // 路径必须**每个用例唯一**：`cargo test` 默认多线程并行，同 pid 同路径会互相冲掉。
    // 用进程内自增序号代替原来的 `as_nanos()`——同样唯一，但目录名不含时间戳，
    // 便于清理时按前缀批量删。
    static SEQ: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let seq = SEQ.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
    /* 临时目录**放仓库内**，不放 `/tmp`：后者是 tmpfs、跨会话共享，
     * 别的会话的残留目录会让本仓测试红绿颠倒（实测过一次 8 红 / 清目录后全绿）。
     * `workspace/` 已 gitignore，且 `/home` 跨 pod 持久。 */
    let dsn = format!(
        "shm://{}/../workspace/tmp/layout-tests/i116_{}_{seq}",
        env!("CARGO_MANIFEST_DIR"),
        std::process::id()
    );
    kvlanglayout::ffi::remove_test_store(&dsn);

    let mut kv = Kv::conn(&dsn);
    init_dirs(&mut kv).unwrap();
    // 裸名必须有声明来源：运行时 boot 会发布这些内建的 /lib/<op> def rwir，
    // 测试直接在空 store 上布局源码，按同样形状补声明（变参）。
    for op in ["println", "print", "cerr"] {
        kvkind::new_defrwir(&mut kv, &format!("/lib/{op}"), 1, 0, true).unwrap();
    }
    let store = TempStore {
        dir: dsn.trim_start_matches("shm://").to_string(),
    };
    (store, kv)
}

fn children_of(kv: &mut Kv, dir: &str) -> Vec<String> {
    kv.list(dir, false, false)
}

fn is_terminator_op(op: &str) -> bool {
    matches!(op, "return" | "goto" | "branch")
}

fn parse_coord(name: &str) -> Option<(i32, i32)> {
    let t = name.trim_end_matches('/');
    if !t.starts_with('[') || !t.ends_with(']') || !t.contains(',') {
        return None;
    }
    let inner = &t[1..t.len() - 1];
    let mut it = inner.split(',');
    let row = it.next()?.parse().ok()?;
    let col = it.next()?.parse().ok()?;
    if it.next().is_some() {
        return None;
    }
    Some((row, col))
}

fn parse_row(name: &str) -> Option<i32> {
    let (row, col) = parse_coord(name)?;
    (col == 0).then_some(row)
}

struct Inst {
    op: String,
    reads: Vec<String>,
    writes: Vec<String>,
}

fn plane(kv: &mut Kv, fn_: &str) -> BTreeMap<i32, Inst> {
    let prefix = format!("/lib/{fn_}/");
    let children = children_of(kv, &prefix);
    let mut slots: BTreeMap<(i32, i32), String> = BTreeMap::new();
    for c in &children {
        let Some((row, col)) = parse_coord(c) else {
            continue;
        };
        let key = format!("{prefix}{c}");
        slots.insert(
            (row, col),
            slot_text(&kv.get_one(&key), &kv.langtype_of(&key)),
        );
    }
    let mut out = BTreeMap::new();
    for ((row, col), text) in slots {
        let e = out.entry(row).or_insert_with(|| Inst {
            op: String::new(),
            reads: Vec::new(),
            writes: Vec::new(),
        });
        if col == 0 {
            e.op = text;
        } else if col < 0 {
            let i = ((-col) as usize).saturating_sub(1);
            if e.reads.len() <= i {
                e.reads.resize(i + 1, String::new());
            }
            e.reads[i] = text;
        } else {
            let i = (col as usize).saturating_sub(1);
            if e.writes.len() <= i {
                e.writes.resize(i + 1, String::new());
            }
            e.writes[i] = text;
        }
    }
    out
}

fn dump_ir(p: &BTreeMap<i32, Inst>) -> String {
    let mut s = String::new();
    for (n, inst) in p {
        if *n == 0 {
            continue;
        }
        s.push_str(&format!("{n}: {}", inst.op));
        if !inst.reads.is_empty() {
            s.push(' ');
            s.push_str(&inst.reads.join(" "));
        }
        if !inst.writes.is_empty() {
            s.push_str(" -> ");
            s.push_str(&inst.writes.join(" "));
        }
        s.push('\n');
    }
    s
}

fn labels_of(kv: &mut Kv, fn_: &str) -> HashMap<String, i32> {
    let dir = format!("/lib/{fn_}/\u{2025}labels/");
    let mut out = HashMap::new();
    for name in children_of(kv, &dir) {
        let n = name.trim_end_matches('/');
        if n.is_empty() {
            continue;
        }
        let key = format!("{dir}{n}");
        let v = kv.get_one(&key);
        let lt = kv.langtype_of(&key);
        if kvkind::kind(&v, &lt) != "int64" {
            continue;
        }
        let disp = kvkind::display(&v, &lt);
        let irseq: i32 = disp
            .split(':')
            .nth(1)
            .unwrap_or_else(|| panic!("label {n} display={disp}"))
            .parse()
            .unwrap_or_else(|_| panic!("label {n} display={disp}"));
        out.insert(n.to_string(), irseq);
    }
    out
}

fn assert_single_plane(kv: &mut Kv, fn_: &str) {
    let children = children_of(kv, &format!("/lib/{fn_}/"));
    assert!(!children.is_empty(), "{fn_}: empty");
    let nested: Vec<_> = children
        .iter()
        .filter(|c| {
            let b = c.trim_end_matches('/');
            b.contains('/') || (b.starts_with('_') && b.contains('['))
        })
        .cloned()
        .collect();
    assert!(
        nested.is_empty(),
        "{fn_} nested/scope keys: {nested:?} all={children:?}"
    );
    let dirs: Vec<_> = children
        .iter()
        .filter(|c| c.ends_with('/') && !c.contains("labels") && parse_coord(c).is_none())
        .cloned()
        .collect();
    assert!(
        dirs.is_empty(),
        "{fn_} extra dirs: {dirs:?} all={children:?}"
    );
    assert!(
        children.iter().any(|c| c.starts_with('[')),
        "{fn_} has no [i,j]: {children:?}"
    );
}

/// 跳转目标的表示**两族不同**，判据必须分开：
///   - `goto` 只写一个目标，落成 `int64` 的 irseq；
///   - `branch` 写作 `读条件 + 两个目标名`，两个目标是 `‥labels/` 的**名字**（`rwir` 槽），
///     不是 irseq——能力表 `rwir _branch(bool #condition, int32 #taken_s0, int32 #not_taken_s0)`
///     的 s0 是编译期对齐用的指令序号，盘上记的是名字，由 `‥labels/` 提供映射。
fn assert_jumps_are_int64(kv: &mut Kv, fn_: &str, p: &BTreeMap<i32, Inst>) {
    let labels = labels_of(kv, fn_);
    let mut saw = false;
    for (n, inst) in p {
        if inst.op != "goto" && inst.op != "branch" {
            continue;
        }
        saw = true;
        let prefix = format!("/lib/{fn_}/");
        if inst.op == "goto" {
            let key = format!("{prefix}[{n},-1]");
            let v = kv.get_one(&key);
            let lt = kv.langtype_of(&key);
            assert_eq!(
                kvkind::kind(&v, &lt),
                "int64",
                "{fn_} [{n},-1] goto {}",
                kvkind::display(&v, &lt)
            );
            let irseq: i32 = slot_text(&v, &lt).parse().unwrap();
            assert!(irseq >= 1, "{fn_} [{n}] goto target {irseq} < 1");
            assert!(p.contains_key(&irseq), "{fn_} [{n}] goto -> missing {irseq}");
            continue;
        }
        for col in [-2, -3] {
            let key = format!("{prefix}[{n},{col}]");
            let v = kv.get_one(&key);
            let lt = kv.langtype_of(&key);
            let name = slot_text(&v, &lt);
            let irseq = labels
                .get(&name)
                .copied()
                .unwrap_or_else(|| panic!("{fn_} [{n},{col}] branch target {name:?} 不在 ‥labels"));
            assert!(irseq >= 1, "{fn_} [{n},{col}] branch target {name} -> {irseq} < 1");
            assert!(
                p.contains_key(&irseq),
                "{fn_} [{n},{col}] branch target {name} -> missing {irseq}"
            );
        }
    }
    assert!(saw, "{fn_}: no goto/branch in\n{}", dump_ir(p));
}

fn assert_no_scope_opcode(p: &BTreeMap<i32, Inst>, fn_: &str) {
    for (n, inst) in p {
        if *n == 0 {
            continue;
        }
        assert_ne!(inst.op, "scope", "{fn_} [{n}] still has scope opcode");
        assert!(
            !inst.op.starts_with('_'),
            "{fn_} [{n}] opcode looks like a lowered label: {}",
            inst.op
        );
        if inst.op == "call" {
            let target = inst.reads.first().map(String::as_str).unwrap_or("");
            assert!(
                !target.contains("_then_")
                    && !target.contains("_else_")
                    && !target.contains("_while_")
                    && !target.contains("_do_")
                    && !target.contains("_if_")
                    && !target.contains("_merge_")
                    && !target.contains("_for_"),
                "{fn_} [{n}] call still targets a scope: {target}"
            );
        }
    }
}

fn compile_fn(src: &str) -> (TempStore, Kv) {
    let (store, mut kv) = fresh_kv();
    compile(&mut kv, src).unwrap();
    (store, kv)
}

#[test]
fn lib_plane_has_no_scope_flat_keys() {
    let (_store, mut kv) = fresh_kv();
    let src = read_tutorial("../tutorial/runtimec/03-control/while.kv");
    compile(&mut kv, &src).unwrap();
    for fn_ in ["sum_to", "first_div7", "sum_odds"] {
        let prefix = format!("/lib/{fn_}/");
        let children = children_of(&mut kv, &prefix);
        assert!(!children.is_empty(), "{fn_}: empty");
        let bad: Vec<_> = children
            .iter()
            .filter(|c| {
                let b = c.trim_end_matches('/');
                b.starts_with('_') && b.contains('[')
            })
            .cloned()
            .collect();
        assert!(
            bad.is_empty(),
            "{fn_} still has scope flat keys: {bad:?} all={children:?}"
        );
        assert!(
            children.iter().any(|c| c.starts_with('[')),
            "{fn_} has no [i,j]: {children:?}"
        );
        // `kvspace` parent listings omit `‥` system segments; query `‥labels/` directly.
        assert!(
            !labels_of(&mut kv, fn_).is_empty(),
            "{fn_} missing ‥labels: {children:?}"
        );
    }
}

#[test]
fn labeled_irseq_is_not_fallen_into() {
    let (_store, mut kv) = fresh_kv();
    let src = read_tutorial("../tutorial/runtimec/03-control/guess.kv");
    compile(&mut kv, &src).unwrap();
    let fn_ = "guess_number";
    let prefix = format!("/lib/{fn_}/");
    let labels = children_of(&mut kv, &format!("{prefix}\u{2025}labels/"));
    assert!(!labels.is_empty(), "no labels");
    let mut labeled = std::collections::HashSet::new();
    for name in &labels {
        let n = name.trim_end_matches('/');
        if n.is_empty() {
            continue;
        }
        let key = format!("{prefix}\u{2025}labels/{n}");
        let v = kv.get_one(&key);
        let lt = kv.langtype_of(&key);
        if kvkind::kind(&v, &lt) != "int64" {
            continue;
        }
        let disp = kvkind::display(&v, &lt);
        let irseq: i32 = disp
            .split(':')
            .nth(1)
            .unwrap_or_else(|| panic!("label {n} display={disp}"))
            .parse()
            .unwrap_or_else(|_| panic!("label {n} display={disp}"));
        labeled.insert(irseq);
    }
    let children = children_of(&mut kv, &prefix);
    let mut ops = std::collections::BTreeMap::new();
    for c in &children {
        if let Some(row) = parse_row(c) {
            ops.insert(row, sig(&kv.get_one(&format!("{prefix}{c}"))));
        }
    }
    for irseq in labeled {
        if irseq <= 1 {
            continue;
        }
        let prev = irseq - 1;
        let op = ops
            .get(&prev)
            .unwrap_or_else(|| panic!("no opcode at [{prev},0] before label {irseq}"));
        assert!(
            is_terminator_op(op),
            "irseq {prev} ({op}) falls through into labeled {irseq}"
        );
    }
}

#[test]
fn br_true_false_are_int64() {
    let (_store, mut kv) = fresh_kv();
    compile(
        &mut kv,
        "rwfunc f(*int64 #X) -> (*int64 #Y) {\n    if (*X > 0) { *X -> *Y } else { 0 -> *Y }\n}\n",
    )
    .unwrap();
    let children = children_of(&mut kv, "/lib/f/");
    let labels = labels_of(&mut kv, "f");
    let mut saw_branch = false;
    for c in &children {
        let Some(row) = parse_row(c) else { continue };
        if sig(&kv.get_one(&format!("/lib/f/[{row},0]"))) != "branch" {
            continue;
        }
        // 条件（列 -1）是产生条件的那个槽的引用，槽文本是 `名字\0类型`，类型必须是 bool；
        // 两个目标（列 -2/-3）是 `‥labels/` 里的名字。
        let ck = format!("/lib/f/[{row},-1]");
        let cond = sig(&kv.get_one(&ck));
        let cond_type = cond.rsplit('\0').next().unwrap_or("");
        assert_eq!(cond_type, "bool", "branch condition {cond:?}");
        for col in [-2, -3] {
            let key = format!("/lib/f/[{row},{col}]");
            let name = sig(&kv.get_one(&key));
            assert!(
                labels.contains_key(&name),
                "branch target {name:?} 不在 ‥labels（列 {col}）"
            );
        }
        saw_branch = true;
    }
    assert!(saw_branch, "no branch in {children:?}");
}

#[test]
fn abs_if_is_numbered_jumps() {
    let (_store, mut kv) = compile_fn(
        "rwfunc abs(*int64 #x) -> (*int64 #r) {\n    if (*x < 0) {\n        0 - *x -> *r\n    } else {\n        *x -> *r\n    }\n}\n",
    );
    assert_single_plane(&mut kv, "abs");
    let p = plane(&mut kv, "abs");
    let ir = dump_ir(&p);
    eprintln!("abs IR:\n{ir}");
    assert_jumps_are_int64(&mut kv, "abs", &p);
    assert_no_scope_opcode(&p, "abs");
    let ops: Vec<_> = p
        .iter()
        .filter(|(n, _)| **n > 0)
        .map(|(_, i)| i.op.as_str())
        .collect();
    assert!(ops.contains(&"branch"), "abs missing branch:\n{ir}");
    assert!(ops.contains(&"goto"), "abs missing goto:\n{ir}");
    assert!(ops.contains(&"return"), "abs missing return:\n{ir}");
    assert!(!ops.contains(&"call"), "abs if lowered to call:\n{ir}");
    let labs = labels_of(&mut kv, "abs");
    assert!(
        labs.keys().any(|k| k.contains("_if_")),
        "abs labels={labs:?}"
    );
    assert!(
        labs.keys().any(|k| k.contains("_then_")),
        "abs labels={labs:?}"
    );
    assert!(
        labs.keys().any(|k| k.contains("_else_")),
        "abs labels={labs:?}"
    );
    assert!(
        labs.keys().any(|k| k.contains("_merge_")),
        "abs labels={labs:?}"
    );
    for (name, irseq) in &labs {
        let inst = p
            .get(irseq)
            .unwrap_or_else(|| panic!("label {name} -> {irseq} missing"));
        assert!(!inst.op.is_empty(), "label {name} -> empty op at {irseq}");
    }
}

#[test]
fn while_back_edge_is_goto_int64() {
    let (_store, mut kv) = compile_fn(
        "rwfunc sum_to(*int64 #n) -> (*int64 #acc) {\n    0 -> *acc\n    i:int64 = 1\n    while (i <= *n) {\n        *acc + i -> *acc\n        i + 1 -> i\n    }\n}\n",
    );
    assert_single_plane(&mut kv, "sum_to");
    let p = plane(&mut kv, "sum_to");
    let ir = dump_ir(&p);
    eprintln!("sum_to IR:\n{ir}");
    assert_jumps_are_int64(&mut kv, "sum_to", &p);
    assert_no_scope_opcode(&p, "sum_to");
    let labs = labels_of(&mut kv, "sum_to");
    let cond = labs
        .iter()
        .find(|(k, _)| k.contains("_while_"))
        .map(|(_, v)| *v)
        .unwrap_or_else(|| panic!("no _while_ label: {labs:?}"));
    let back = p.iter().any(|(n, inst)| {
        *n > 0
            && inst.op == "goto"
            && inst
                .reads
                .first()
                .map(|s| s.parse() == Ok(cond))
                .unwrap_or(false)
    });
    assert!(
        back,
        "while body has no goto {cond}:\n{ir}\nlabels={labs:?}"
    );
    assert!(
        !p.values().any(|i| i.op == "call"),
        "while lowered to call:\n{ir}"
    );
}

#[test]
fn break_is_goto_exit() {
    let (_store, mut kv) = compile_fn(
        "rwfunc f() -> (*int64 #i) {\n    0 -> *i\n    while (*i < 10) {\n        if (*i == 5) {\n            break\n        }\n        *i = *i + 1\n    }\n}\n",
    );
    assert_single_plane(&mut kv, "f");
    let p = plane(&mut kv, "f");
    let ir = dump_ir(&p);
    eprintln!("break IR:\n{ir}");
    assert_jumps_are_int64(&mut kv, "f", &p);
    assert_no_scope_opcode(&p, "f");
    let labs = labels_of(&mut kv, "f");
    let exit = labs
        .iter()
        .find(|(k, _)| k.contains("_exit_"))
        .map(|(_, v)| *v)
        .unwrap_or_else(|| panic!("no _exit_ label: {labs:?}"));
    let to_exit = p
        .iter()
        .filter(|(_, inst)| {
            inst.op == "goto"
                && inst
                    .reads
                    .first()
                    .map(|s| s.parse() == Ok(exit))
                    .unwrap_or(false)
        })
        .count();
    assert!(
        to_exit >= 1,
        "break did not emit goto {exit}:\n{ir}\nlabels={labs:?}"
    );
}

#[test]
fn continue_is_goto_cond() {
    let (_store, mut kv) = compile_fn(
        "rwfunc f() -> (*int64 #acc) {\n    0 -> *acc\n    i:int64 = 1\n    while (i <= 5) {\n        if (i == 3) {\n            i = i + 1\n            continue\n        }\n        *acc = *acc + i\n        i = i + 1\n    }\n}\n",
    );
    assert_single_plane(&mut kv, "f");
    let p = plane(&mut kv, "f");
    let ir = dump_ir(&p);
    eprintln!("continue IR:\n{ir}");
    assert_jumps_are_int64(&mut kv, "f", &p);
    assert_no_scope_opcode(&p, "f");
    let labs = labels_of(&mut kv, "f");
    let cond = labs
        .iter()
        .find(|(k, _)| k.contains("_while_"))
        .map(|(_, v)| *v)
        .unwrap_or_else(|| panic!("no _while_ label: {labs:?}"));
    let to_cond = p
        .iter()
        .filter(|(_, inst)| {
            inst.op == "goto"
                && inst
                    .reads
                    .first()
                    .map(|s| s.parse() == Ok(cond))
                    .unwrap_or(false)
        })
        .count();
    assert!(to_cond >= 2, "continue+latch should goto cond {cond} at least twice, got {to_cond}:\n{ir}\nlabels={labs:?}");
}

#[test]
fn for_is_br_goto_single_plane() {
    let (_store, mut kv) = compile_fn(
        // Declare container before member writes (`lower::check_map_defined`).
        "rwfunc f() -> () {\n    data:'[int64]'int64 = {}\n    data·0 = 0\n    data·1 = 1\n    for (x in data) {\n        x -> _\n    }\n}\n",
    );
    assert_single_plane(&mut kv, "f");
    let p = plane(&mut kv, "f");
    let ir = dump_ir(&p);
    eprintln!("for IR:\n{ir}");
    assert_jumps_are_int64(&mut kv, "f", &p);
    assert_no_scope_opcode(&p, "f");
    let labs = labels_of(&mut kv, "f");
    assert!(
        labs.keys().any(|k| k.contains("_for_")),
        "for labels={labs:?}"
    );
    assert!(p.values().any(|i| i.op == "branch"), "for missing branch:\n{ir}");
    assert!(
        !p.values().any(|i| i.op == "call"
            && i.reads
                .first()
                .map(|s| s.contains("_for_"))
                .unwrap_or(false)),
        "for still calls a scope:\n{ir}"
    );
}

#[test]
fn nested_if_while_single_plane() {
    let (_store, mut kv) = compile_fn(
        "rwfunc f() -> (*int64 #acc) {\n    0 -> *acc\n    i:int64 = 1\n    while (i <= 3) {\n        if (i == 2) {\n            *acc = *acc + i\n        } else {\n            *acc = *acc + 1\n        }\n        i = i + 1\n    }\n}\n",
    );
    assert_single_plane(&mut kv, "f");
    let p = plane(&mut kv, "f");
    assert_jumps_are_int64(&mut kv, "f", &p);
    assert_no_scope_opcode(&p, "f");
    let brs = p.values().filter(|i| i.op == "branch").count();
    assert!(
        brs >= 2,
        "nested if+while should have >=2 branch, got {brs}:\n{}",
        dump_ir(&p)
    );
}

#[test]
fn tutorial_control_files_single_plane() {
    for (file, fns) in [
        ("../tutorial/runtimec/03-control/if.kv", &["my·abs"][..]),
        (
            "../tutorial/runtimec/03-control/while.kv",
            &["sum_to", "first_div7", "sum_odds"][..],
        ),
        (
            "../tutorial/runtimec/03-control/guess.kv",
            &["guess_number"][..],
        ),
        (
            "../tutorial/runtimec/03-control/classify.kv",
            &["classify"][..],
        ),
        ("../tutorial/runtimec/03-control/for.kv", &["test"][..]),
    ] {
        let (_store, mut kv) = fresh_kv();
        // 找不到就红并指名——路径会随 tutorial 分组调整而变，
        // 静默跳过会让这条用例变成空跑。
        let src = std::fs::read_to_string(file)
            .unwrap_or_else(|e| panic!("读不到语料 {file:?}（tutorial 分组可能变了）: {e}"));
        compile(&mut kv, &src).unwrap();
        for fn_ in fns {
            assert_single_plane(&mut kv, fn_);
            let p = plane(&mut kv, fn_);
            assert_jumps_are_int64(&mut kv, fn_, &p);
            assert_no_scope_opcode(&p, fn_);
        }
    }
}
