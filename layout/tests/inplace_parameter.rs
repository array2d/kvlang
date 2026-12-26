mod support;

use kvlanglayout::{compile, format, init_dirs, kvkind, printlib, vet, vet_with_store, Kv};
use std::sync::atomic::{AtomicUsize, Ordering};
use support::TempDirectory;

static SEQ: AtomicUsize = AtomicUsize::new(0);

fn fresh_kv() -> (TempDirectory, Kv) {
    let dir = TempDirectory::new(&format!(
        "inplace_parameter_{}",
        SEQ.fetch_add(1, Ordering::SeqCst)
    ));
    let mut kv = Kv::conn(&dir.dsn());
    init_dirs(&mut kv).unwrap();
    (dir, kv)
}

fn passes(src: &str) -> bool {
    vet(src).is_ok()
}

fn diagnostic(src: &str) -> String {
    match vet(src) {
        Ok(()) => String::new(),
        Err(message) => message,
    }
}

#[test]
fn inplace_positive_same_instruction_read_write() {
    let src = "\
def add_to(*int64 #n, *int64 #d) -> (inplace *int64 #acc) {
\t*acc + *d -> *acc
}
";
    assert!(
        passes(src),
        "同指令读写的 inplace 应当通过；诊断={:?}",
        diagnostic(src)
    );
}

#[test]
fn inplace_negative_never_read() {
    let src = "\
def only_write(*int64 #a) -> (inplace *int64 #acc) {
\t5 -> *acc
}
";
    let message = diagnostic(src);
    assert!(!message.is_empty(), "只写不读的 inplace 必须被拒");
    assert!(
        message.contains("从未被读"),
        "诊断应指名第 1 条（从未被读），实际={message:?}"
    );
}

#[test]
fn inplace_negative_never_write() {
    let src = "\
def only_read(*int64 #a) -> (inplace *int64 #acc) {
\t*acc -> x:int64
\t_print(x)
}
";
    let message = diagnostic(src);
    assert!(!message.is_empty(), "只读不写的 inplace 必须被拒");
    assert!(
        message.contains("从未被写"),
        "诊断应指名第 2 条（从未被写），实际={message:?}"
    );
}

#[test]
fn inplace_negative_read_then_overwrite() {
    let src = "\
def read_then_overwrite(*int64 #a) -> (inplace *int64 #acc) {
\t*acc -> x:int64
\t5 -> *acc
\t_print(x)
}
";
    let message = diagnostic(src);
    assert!(
        !message.is_empty(),
        "`*p -> x; 5 -> *p` 不是 inplace，必须被拒"
    );
    assert!(
        message.contains("没有**同一条指令**同时读写它"),
        "诊断应指名第 3 条（无同指令读写），实际={message:?}"
    );
}

#[test]
fn inplace_rejected_on_read_parameter() {
    let src = "\
def bad(inplace *int64 #a) -> (*int64 #acc) {
\t*a + 1 -> *acc
}
";
    assert!(!passes(src), "读参上的 inplace 必须被拒");
}

#[test]
fn inplace_multiple_parameters_each_validated() {
    let src = "\
def two(*int64 #d) -> (inplace *int64 #a, inplace *int64 #b) {
\t*a + d -> *a
\tb -> x:int64
\t5 -> *b
}
";
    let message = diagnostic(src);
    assert!(
        !message.is_empty(),
        "第二个 inplace 参数不满足第 3 条，必须报"
    );
    assert!(
        message.contains("`b`"),
        "诊断应指向不满足的那个参数 `b`，实际={message:?}"
    );
}

#[test]
fn plain_write_parameters_cannot_be_read() {
    vet("def set() -> (*int64 #acc) {\n5 -> *acc\n}\n").unwrap();
    for body in ["*acc -> x:int64", "5 -> *acc\n_print(*acc)", "*acc + 1 -> *acc"] {
        let source = format!("def bad() -> (*int64 #acc) {{\n{body}\n}}\n");
        assert!(diagnostic(&source).contains("inplace"));
    }
}

#[test]
fn rwkernel_decl_supports_inplace_on_write_parameter_and_rejects_on_read() {
    let valid = "def _accumulate(int64 #delta) -> (inplace int64 #acc) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_accumulate(uint64_t a) { return a; }\"# }\n";
    assert!(
        passes(valid),
        "inplace on an rwkernel write param must pass; diag={:?}",
        diagnostic(valid)
    );
    let formatted = format(valid).unwrap();
    assert!(
        formatted.contains("inplace int64 #acc"),
        "format must keep inplace on rwkernel write params, got={formatted:?}"
    );

    let invalid = "def _bad_op(inplace int64 #delta) -> (int64 #acc)\n";
    assert!(
        !passes(invalid),
        "inplace on an rwkernel read param must be rejected"
    );
    assert!(
        diagnostic(invalid).contains("rwfunc 或 rwkernel 的写参"),
        "diagnostic must name rwfunc or rwkernel write params, got={:?}",
        diagnostic(invalid)
    );
}

#[test]
fn compile_persists_inplace_in_kvspace_and_printlib_reconstructs_it() {
    let (_store, mut kv) = fresh_kv();
    let src = concat!(
        "def _native_acc(int64 #d) -> (inplace int64 #acc) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_native_acc(uint64_t a) { return a; }\"# }\n",
        "def add_to(*int64 #d) -> (inplace *int64 #acc) {\n",
        "    *acc + *d -> *acc\n",
        "}\n",
    );
    compile(&mut kv, src).unwrap();

    for base in ["/lib/add_to", "/lib/_native_acc"] {
        for column in [-1, 1] {
            let wire = kv.get_one(&format!("{base}/.param/[0,{column}]"));
            let parameter = kvkind::def_param_full(&wire).unwrap();
            assert_eq!(parameter.value_type(), "int64");
            assert_eq!(parameter.inplace, column > 0);
            assert!(!parameter.optional);
            assert!(kv.get_one(&format!("{base}/[0,{column}]")).is_empty());
        }
    }
    let src_copy = kvkind::value_string(&kv.get_one("/lib/add_to/.src"));
    assert!(
        src_copy.contains("inplace *int64 #acc"),
        ".src must keep inplace before the type, got={src_copy:?}"
    );
    let dumped = printlib(&mut kv, "/lib/add_to");
    assert!(
        dumped.contains("inplace *int64 #acc)"),
        "printlib must restore inplace from .param/[0,1], got={dumped:?}"
    );
    assert!(dumped.contains(".param/[0,1] def langtype:inplace *int64 #acc"), "{dumped}");
    assert!(dumped.contains(".text/[0,0] rwfunc"), "{dumped}");
    let full_dump = printlib(&mut kv, "/lib");
    assert!(
        !full_dump.contains("def native_acc()"),
        "printlib(/lib) printed a def rwkernel as an empty rwfunc, got={full_dump:?}"
    );
    assert!(
        full_dump.contains("/lib/_native_acc/.param/[0,1] def langtype:inplace int64 #acc"),
        "printlib(/lib) must list the def rwkernel write slot, got={full_dump:?}"
    );

    assert_eq!(record(&mut kv, "/lib/add_to"), "CONDITIONALLY_RESUMABLE:0<-caller");
}

#[test]
fn inplace_supports_member_writes_and_delegation_and_crash_resume_propagation() {
    let member_src = "\
struct Counter {
    x:int64=0
}
def bump(*int64 #d) -> (inplace */lib/Counter #p) {
    (*p)/x + *d -> (*p)/x
}
";
    assert!(
        passes(member_src),
        "member read+write in one instruction must pass; diag={:?}",
        diagnostic(member_src)
    );

    let (_store, mut kv) = fresh_kv();
    let delegate_src = concat!(
        "def _native_acc(int64 #d) -> (inplace int64 #acc) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_native_acc(uint64_t a) { return a; }\"# }\n",
        "def wrap_acc(*int64 #d) -> (inplace *int64 #acc) {\n",
        "    _native_acc(*d) -> *acc\n",
        "}\n",
        "def local_caller() -> () {\n",
        "    10 -> v:int64\n",
        "    wrap_acc(5) -> v\n",
        "}\n",
        "lib global_caller {\n",
        "    10 -> /tmp/inplace_global_target\n",
        "    wrap_acc(5) -> /tmp/inplace_global_target\n",
        "}\n",
    );
    compile(&mut kv, delegate_src).unwrap();

    assert_eq!(
        record(&mut kv, "/lib/wrap_acc"),
        "NOT_RESUMABLE:0:unverified:_native_acc"
    );
    assert_eq!(
        record(&mut kv, "/lib/local_caller"),
        "NOT_RESUMABLE:1:callee:wrap_acc"
    );
    assert_eq!(
        record(&mut kv, "/lib/global_caller/init"),
        "NOT_RESUMABLE:1:callee:wrap_acc"
    );
}


fn record(kv: &mut Kv, func_dir: &str) -> String {
    kvkind::value_string(&kv.get_one(&format!("{func_dir}/\u{2025}crash_resume")))
}

fn verdicts(src: &str, names: &[&str]) -> Vec<String> {
    let (_store, mut kv) = fresh_kv();
    compile(&mut kv, src).unwrap();
    names
        .iter()
        .map(|n| record(&mut kv, &format!("/lib/{n}")))
        .collect()
}

const NATIVE_ACC: &str = "def _native_acc(int64 #d) -> (inplace int64 #acc) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_native_acc(uint64_t a) { return a; }\"# }\n";

#[test]
fn crash_resume_self_increment_anchors_at_initial_write() {
    let src = "def inc() -> () {\n\tx:int64 = 1\n\tx = x + 1\n\t_println(x)\n}\n";
    assert_eq!(verdicts(src, &["inc"]), ["CONDITIONALLY_RESUMABLE:1<-0"]);
}

#[test]
fn crash_resume_loop_increment_needs_entry() {
    let src = "def lp() -> () {\n\ti:int64 = 0\n\twhile (i < 10) {\n\t\ti = i + 1\n\t}\n}\n";
    assert_eq!(verdicts(src, &["lp"]), ["CONDITIONALLY_RESUMABLE:4<-entry"]);
}

#[test]
fn crash_resume_window_tracks_each_inplace_parameter() {
    let src = concat!(
        "def window(*int64 #b0) -> (inplace *int64 #c, inplace *int64 #x) {\n",
        "\t*b0 + 0 -> b:int64\n\t*c + 1 -> *c\n\t*x + b -> *x\n}\n",
    );
    assert_eq!(verdicts(src, &["window"]), ["CONDITIONALLY_RESUMABLE:1<-caller,2<-caller"]);
}

#[test]
fn crash_resume_parameter_rmw_defers_to_caller() {
    let src = format!(
        "{NATIVE_ACC}{}{}{}{}",
        "def add_to(*int64 #d) -> (inplace *int64 #acc) {\n\t*acc + *d -> *acc\n}\n",
        "def set0() -> (inplace *[]int64 #acc) {\n\t(*acc)[0] = 9\n}\n",
        "def outer() -> (inplace *[]int64 #x) {\n\tset0() -> *x\n}\n",
        "def wrap_acc(*int64 #d) -> (inplace *int64 #acc) {\n\t_native_acc(*d) -> *acc\n}\n",
    );
    assert_eq!(
        verdicts(&src, &["add_to", "set0", "outer", "wrap_acc"]),
        [
            "CONDITIONALLY_RESUMABLE:0<-caller",
            "CONDITIONALLY_RESUMABLE:0<-caller",
            "CONDITIONALLY_RESUMABLE:0<-caller",
            "NOT_RESUMABLE:0:unverified:_native_acc"
        ]
    );
}

#[test]
fn crash_resume_callers_of_a_reading_callee() {
    let src = concat!(
        "def add_to(*int64 #d) -> (inplace *int64 #acc) {\n\t*acc + *d -> *acc\n}\n",
        "def local_caller() -> () {\n\t10 -> v:int64\n\tadd_to(5) -> v\n}\n",
        "lib global_caller {\n\t10 -> /tmp/g\n\tadd_to(5) -> /tmp/g\n}\n",
    );
    assert_eq!(
        verdicts(src, &["local_caller", "global_caller/init"]),
        ["CONDITIONALLY_RESUMABLE:1<-0", "NOT_RESUMABLE:1:/tmp/g"]
    );
}

#[test]
fn crash_resume_plain_unresolved_and_inplace_read() {
    let src = concat!(
        "def plain(*int64 #a) -> (*int64 #r) {\n\tb:int64 = *a + 1\n\tb -> *r\n}\n",
        "def unres() -> () {\n\t0 -> v:int64\n\text/f(1) -> v\n}\n",
        "def bump() -> (inplace *int64 #acc) {\n\t*acc + 1 -> *acc\n}\n",
        "def user() -> () {\n\tv:int64 = 3\n\tbump() -> v\n\t_println(v)\n}\n",
    );
    assert_eq!(
        verdicts(src, &["plain", "unres", "user"]),
        [
            "ALWAYS_RESUMABLE",
            "NOT_RESUMABLE:1:callee:ext/f",
            "CONDITIONALLY_RESUMABLE:1<-0"
        ]
    );
}

#[test]
fn crash_resume_read_then_overwrite_and_join() {
    let src = concat!(
        "def rto(*int64 #c) -> () {\n\ta:int64 = 1\n\tif (*c > 0) {\n",
        "\t\ta -> t:int64\n\t\tt + 1 -> a\n\t\ta + t -> a\n\t\t_println(a)\n\t}\n}\n",
        "def join(*int64 #c) -> () {\n\tx:int64 = 0\n\tif (*c > 0) {\n\t\tx = 5\n",
        "\t} else {\n\t\tx = 7\n\t}\n\tx = x + 1\n\t_println(x)\n}\n",
    );
    assert_eq!(
        verdicts(src, &["rto", "join"]),
        [
            "CONDITIONALLY_RESUMABLE:6<-5",
            "CONDITIONALLY_RESUMABLE:8<-entry"
        ]
    );
}

#[test]
fn crash_resume_anchor_regressions() {
    let src = format!(
        "{NATIVE_ACC}{}{}{}{}",
        "def g1() -> () {\n\t1 -> s:int64\n\ts -> t:int64\n\t100 -> s\n\t_native_acc(t) -> s\n}\n",
        "lib g2b {\n\t0 -> s:int64\n\t/tmp/g -> u:int64\n\tu -> v:int64\n\t7 -> /tmp/g\n\t_native_acc(v) -> s\n}\n",
        "def g4() -> () {\n\t0 -> i:int64\n\t0 -> s:int64\n\twhile (i < 3) {\n\t\t_native_acc(i) -> s\n\t\ti + 1 -> i\n\t}\n}\n",
        "def g5() -> () {\n\t0 -> i:int64\n\ta:[]int64 = [1, 2, 3]\n\twhile (i < 3) {\n\t\ta[0] = a[0] + i\n\t\ti + 1 -> i\n\t}\n}\n",
    );
    assert_eq!(
        verdicts(&src, &["g1", "g2b/init", "g4", "g5"]),
        [
            "NOT_RESUMABLE:3:unverified:_native_acc",
            "NOT_RESUMABLE:4:unverified:_native_acc",
            "NOT_RESUMABLE:5:unverified:_native_acc",
            "CONDITIONALLY_RESUMABLE:7<-entry,8<-entry"
        ]
    );
}

#[test]
fn store_resident_callees_are_resolved() {
    let (_store, mut kv) = fresh_kv();
    compile(
        &mut kv,
        &format!("lib mp {{\n{NATIVE_ACC}}}\n"),
    )
    .unwrap();
    compile(
        &mut kv,
        "lib mp {\n\tdef add_to(*int64 #d) -> (inplace *int64 #acc) {\n\t\t*acc + *d -> *acc\n\t}\n}\n",
    )
    .unwrap();
    let h = "lib other {\n\tdef h(*int64 #d) -> (inplace *int64 #acc) {\n\t\tmp/_native_acc(*d) -> *acc\n\t}\n}\n";
    assert!(!passes(h), "without the store the callee mark is unknown");
    vet_with_store(&mut kv, h).unwrap();
    compile(
        &mut kv,
        concat!(
            "lib other {\n",
            "\tdef g() -> () {\n\t\t1 -> v:int64\n\t\tmp/_native_acc(5) -> v\n\t}\n",
            "\tdef h(*int64 #d) -> (inplace *int64 #acc) {\n\t\tmp/_native_acc(*d) -> *acc\n\t}\n",
            "\tdef k(*int64 #d) -> (inplace *int64 #x) {\n\t\tmp/add_to(*d) -> *x\n\t}\n",
            "}\n",
        ),
    )
    .unwrap();
    assert_eq!(
        record(&mut kv, "/lib/other/g"),
        "NOT_RESUMABLE:1:unverified:mp/_native_acc"
    );
    assert_eq!(
        record(&mut kv, "/lib/other/h"),
        "NOT_RESUMABLE:0:unverified:mp/_native_acc"
    );
    assert_eq!(
        record(&mut kv, "/lib/other/k"),
        "NOT_RESUMABLE:0:callee:mp/add_to"
    );
}

#[test]
fn inplace_recursion_does_not_justify_itself() {
    for body in [
        "\tif (*n > 0) {\n\t\tf(*n - 1) -> *acc\n\t} else {\n\t\t5 -> *acc\n\t}\n",
        "\t5 -> *acc\n\tf(0) -> *acc\n",
    ] {
        let src = format!("def f(*int64 #n) -> (inplace *int64 #acc) {{\n{body}}}\n");
        assert!(
            diagnostic(&src).contains("从未被读"),
            "recursion must not credit itself: {src}"
        );
    }
    let mutual = concat!(
        "def a(*int64 #n) -> (inplace *int64 #acc) {\n\tb(*n) -> *acc\n}\n",
        "def b(*int64 #n) -> (inplace *int64 #acc) {\n\ta(*n) -> *acc\n}\n",
    );
    assert!(!passes(mutual), "mutual recursion must not credit itself");
    let verified = concat!(
        "def add_to(*int64 #d) -> (inplace *int64 #acc) {\n\t*acc + *d -> *acc\n}\n",
        "def wrap(*int64 #d) -> (inplace *int64 #acc) {\n\tadd_to(*d) -> *acc\n}\n",
    );
    assert!(
        passes(verified),
        "a verified callee mark counts: {}",
        diagnostic(verified)
    );
}

#[test]
fn inplace_reads_ignore_literals_member_keys_and_shadowing() {
    for src in [
        "def f() -> (inplace *char/utf8 #acc) {\n\t\"acc\" -> *acc\n}\n",
        "def f(*int64 #d) -> (inplace *int64 #acc) {\n\t_println(\"acc\") -> *acc\n}\n",
        "struct S {\n\tacc:int64=0\n}\ndef f(*/lib/S #q) -> (inplace *int64 #acc) {\n\t(*q)/acc -> *acc\n}\n",
    ] {
        assert!(diagnostic(src).contains("从未被读"), "must be rejected as never read: {src}");
    }
    let shadow = "def f(*[]int64 #d) -> (inplace *int64 #acc) {\n\t0 -> *acc\n\tfor (acc in *d) {\n\t\tacc + 1 -> *acc\n\t}\n}\n";
    assert!(
        diagnostic(shadow).contains("shadows a parameter"),
        "{}",
        diagnostic(shadow)
    );
    let write_shadow =
        "def f(*[]int64 #d) -> (*int64 #r) {\n\tfor (r in *d) {\n\t\t_print(r)\n\t}\n}\n";
    assert!(
        diagnostic(write_shadow).contains("shadows a parameter"),
        "{}",
        diagnostic(write_shadow)
    );
    assert!(!passes(
        "def f(*[]int64 #d) -> () {\n\tfor (d in *d) {\n\t\t_print(d)\n\t}\n}\n"
    ));
}

#[test]
fn inplace_dynamic_member_write_counts() {
    let src = "def put(*int64 #k, *int64 #v) -> (inplace *'[int64]'int64 #m) {\n\t(*m)/{k} + *v -> (*m)/{k}\n}\n";
    assert!(
        passes(src),
        "dynamic member RMW must pass: {}",
        diagnostic(src)
    );
}

#[test]
fn vet_with_store_sees_same_unit_rwkernel_decls() {
    let src = "def _native_acc(int64 #d) -> (int64 #acc) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_native_acc(uint64_t a) { return a; }\"# }\ndef w(*int64 #d) -> (*int64 #acc) {\n\t_native_acc(*d) -> *acc\n}\n";
    let (_store, mut kv) = fresh_kv();
    assert!(
        vet_with_store(&mut kv, src).is_ok(),
        "{:?}",
        vet_with_store(&mut kv, src)
    );
    let (_store2, mut kv2) = fresh_kv();
    assert!(compile(&mut kv2, src).is_ok());
}

#[test]
fn inplace_dynamic_member_write_survives_format() {
    let src = "def put(*int64 #k, *int64 #v) -> (inplace *'[int64]'int64 #m) {\n\t(*m)/{k} + *v -> (*m)/{k}\n}\n";
    let formatted = format(src).unwrap();
    assert!(
        passes(&formatted),
        "{formatted}\n{}",
        diagnostic(&formatted)
    );
}

#[test]
fn duplicate_definitions_cannot_replace_inplace_permissions() {
    let rwfunc = concat!(
        "def g(*int64 #d) -> (inplace *int64 #acc) {\n\t*acc + *d -> *acc\n}\n",
        "def g(*int64 #d) -> (*int64 #acc) {\n\t*d -> *acc\n}\n",
        "def f(*int64 #d) -> (inplace *int64 #r) {\n\tg(*d) -> *r\n}\n",
    );
    assert!(
        diagnostic(rwfunc).contains("duplicate definition"),
        "{}",
        diagnostic(rwfunc)
    );
    let rwkernel = concat!(
        "def _n(int64 #d) -> (inplace int64 #acc) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_n(uint64_t a) { return a; }\"# }\n",
        "def _n(int64 #d) -> (int64 #acc) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_n(uint64_t a) { return a; }\"# }\n",
        "def f(*int64 #d) -> (inplace *int64 #r) {\n\t_n(*d) -> *r\n}\n",
    );
    assert!(
        diagnostic(rwkernel).contains("duplicate definition"),
        "{}",
        diagnostic(rwkernel)
    );
}

#[test]
fn declared_kernel_inplace_mark_applies_to_add() {
    let src = "def _add(int64 #a, int64 #b) -> (inplace int64 #acc) { c = r#\"#include <stdint.h>\nuint64_t rwkernel_add(uint64_t a, uint64_t b) { return a + b; }\"# }\ndef f(*int64 #x) -> (inplace *int64 #r) {\n\t_add(*x, 1) -> *r\n}\n";
    assert!(passes(src), "{}", diagnostic(src));
}
