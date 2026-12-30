mod support;

use kvlanglayout::{compile, init_dirs, kvkind, Kv};
use std::sync::atomic::{AtomicUsize, Ordering};
use support::TempDirectory;

static SEQ: AtomicUsize = AtomicUsize::new(0);

fn verdicts(src: &str, names: &[&str]) -> Vec<String> {
    let dir = TempDirectory::new(&format!(
        "crash_resume_cases_{}",
        SEQ.fetch_add(1, Ordering::SeqCst)
    ));
    let mut kv = Kv::conn(&dir.dsn());
    init_dirs(&mut kv).unwrap();
    let increment = "def accumulate(*int64 #amount) -> (inplace *int64 #target) {\n*target + *amount -> *target\n}\n";
    compile(&mut kv, &format!("{increment}{src}")).unwrap();
    names
        .iter()
        .map(|n| kvkind::value_string(&kv.get_one(&format!("/lib/{n}/\u{2025}crash_resume"))))
        .collect()
}

#[test]
fn vthread_ops_are_never_replayed() {
    let src = "def greet() -> () {\n\treturn\n}\ndef test() -> () {\n\tx:int64 = 0\n\tname:[]char/utf32 = \"greet\"\n\tvthread/_call(name)\n\taccumulate(1) -> x\n}\ndef test2() -> () {\n\tx:int64 = 0\n\tvthread/_create(\"greet\") -> vid:char/utf8\n\tvthread/_run(vid)\n\taccumulate(1) -> x\n}\n";
    assert_eq!(
        verdicts(src, &["test", "test2"]),
        [
            "NOT_RESUMABLE:2:callee:vthread/call",
            "NOT_RESUMABLE:1:callee:vthread/create"
        ]
    );
}

#[test]
fn volatile_result_blocks_the_range() {
    let src = "def pick(*uint64 #k) -> (*int64 #x, *int64 #y) {\n\tif (*k == 0) {\n\t\t1 -> *x\n\t} else {\n\t\t1 -> *y\n\t}\n}\nlib f/ {\n\ta:int64 = 0\n\tb:int64 = 0\n\ts:int64 = 0\n\tk:uint64 = random/_intn(2)\n\tpick(k) -> a, b\n\taccumulate(1) -> s\n\ta -> /tmp/rev_a_a\n\tb -> /tmp/rev_a_b\n}\n";
    assert_eq!(
        verdicts(src, &["f/init"]),
        ["NOT_RESUMABLE:5:volatile:random/intn"]
    );
}

#[test]
fn volatile_key_blocks_the_range() {
    let src = "lib f/ {\n\tx:int64 = 0\n\tm/:'uint64'int64 = {}\n\tk:uint64 = random/_intn(100)\n\t1 -> m/{k}\n\taccumulate(1) -> x\n\tx -> /tmp/rev_a_x\n\tm/ -> /tmp/rev_a_m/\n}\n";
    assert_eq!(
        verdicts(src, &["f/init"]),
        ["NOT_RESUMABLE:5:volatile:random/intn"]
    );
}

#[test]
fn map_replacement_preserves_external_write_barriers() {
    let src = "lib f/ {\n\tm/:'[]char/utf8'int64 = {}\n\t5 -> m/b\n\tx:int64 = 0\n\tm/:'[]char/utf8'int64 = {}\n\t8 -> m/b\n\tm/b -> t:int64\n\tt + 1 -> m/b\n\taccumulate(t) -> x\n\tx -> /tmp/rev_a_x\n}\n";
    assert_eq!(verdicts(src, &["f/init"]), ["NOT_RESUMABLE:7:/tmp/rev_a_x"]);
}

#[test]
fn member_of_lowering_temp_is_heap() {
    let src = "def Node/ {\n\tv:int64=0\n}\ndef g() -> (*/lib/Node/ #n) {\n\t(*n)/v -> t:int64\n\tt + 1 -> (*n)/v\n\tt = t + 1\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("inplace"));
}

#[test]
fn container_copy_binds_an_alias() {
    let src = "lib f/ {\n\tm1/:'[]char/utf8'int64 = {}\n\t5 -> m1/b\n\tm2/:'[]char/utf8'int64 = {}\n\tm2/ = m1/\n\tx:int64 = 0\n\tm1/b -> t:int64\n\tt + 1 -> m2/b\n\taccumulate(t) -> x\n\tx -> /tmp/rev_a_x\n}\n";
    assert_eq!(verdicts(src, &["f/init"]), ["NOT_RESUMABLE:7:/tmp/rev_a_x"]);
}

#[test]
fn map_copy_binds_an_alias() {
    let src = "def P/ {\n\tv:int64=0\n\tw:int64=0\n}\nlib f/ {\n\tm1/:'[]char/utf8'int64 = {}\n\tm2/:'[]char/utf8'int64 = {}\n\t5 -> m2/b\n\tx:int64 = 0\n\tm2/ = m1/\n\tm2/b -> t:int64\n\tt + 1 -> m2/b\n\taccumulate(t) -> x\n\tp/:P/ = {}\n\tq/:P/ = {v=1}\n\tp/ = q/\n\tx -> /tmp/rev_a_x\n}\n";
    assert_eq!(verdicts(src, &["f/init"]), ["NOT_RESUMABLE:7:/tmp/rev_a_x"]);
}

#[test]
fn string_key_does_not_declare_a_group() {
    let src = "lib f/ {\n\tp:[]char/utf8 = \"/tmp/rev_a_x\"\n\tx:int64 = 0\n\t/tmp/rev_a_x/k -> t:int64\n\tt + 1 -> p/k\n\taccumulate(t) -> x\n\tx -> /tmp/rev_a_out\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("undefined container"));
}

#[test]
fn stack_address_rejects_dereferenced_parameter() {
    let src = "def f(*int64 #a) -> () {\n\tvthread/_abskey(*a) -> p:*int64\n\tx:int64 = 0\n\t*a -> t:int64\n\t5 -> *p\n\taccumulate(t) -> x\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("vthread/_abskey"));
}

#[test]
fn escape_through_callee() {
    let src = "def leak(**int64 #x) -> (**int64 #out) {\n\t*x -> *out\n}\ndef f() -> () {\n\tv:int64 = 1\n\toriginal:*int64 = vthread/_abskey(v)\n\tp:*int64 = None\n\tleak(original) -> p\n\ts:int64 = 0\n\tv -> t:int64\n\t5 -> *p\n\ts = s + t\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("动态路径"));
}

#[test]
fn reject_local_read_write_alias() {
    let src = "def f(*int64 #a) -> (*int64 #r) {\n\t*a -> *r\n\tx:int64 = 0\n\t*a -> t:int64\n\tt + 1 -> *r\n\taccumulate(t) -> x\n\t_println(x)\n}\ndef h() -> () {\n\t5 -> v:int64\n\tf(v) -> v\n\t_println(v)\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("both input and output"));
}

#[test]
fn reject_global_read_write_alias() {
    let src = "def f(*int64 #input) -> (*int64 #result) {\n\t*input + 1 -> *result\n}\nlib caller/ {\n\tf(/tmp/rev_a_g) -> /tmp/rev_a_g\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("both input and output"));
}

#[test]
fn pointer_copy_keeps_kill_of_target() {
    let src = "def f(*int64 #n) -> (*int64 #r) {\n\ts:int64 = 0\n\ti:int64 = 0\n\twhile (i < *n) {\n\t\ti = i + 1\n\t\tif (i == 2) {\n\t\t\tcontinue\n\t\t}\n\t\tif (i == 5) {\n\t\t\tbreak\n\t\t}\n\t\ts = s + i\n\t}\n\ts -> *r\n}\ndef g() -> () {\n\tx:int64 = 1\n\tvthread/_abskey(x) -> p:*int64\n\tq:*int64 = p\n\ty:int64 = 0\n\tx -> t:int64\n\t9 -> *q\n\taccumulate(t) -> y\n\t_println(y)\n}\n";
    assert_eq!(verdicts(src, &["g"]), ["CONDITIONALLY_RESUMABLE:6<-0"]);
}


#[test]
fn ndarray_set_changes_the_bound_write_key() {
    let src = "def test() -> () {\n\ta:[]int64 = [1, 2, 3]\n\tb:[]int64 = [0, 0, 0]\n\tx:int64 = 0\n\tt:int64 = a[0]\n\tndarray/_set(0, 9) -> a\n\taccumulate(t) -> x\n\t_println(x)\n\t_println(a)\n\t_println(b)\n}\n";
    assert_eq!(
        verdicts(src, &["test"]),
        ["CONDITIONALLY_RESUMABLE:4<-entry,5<-entry"]
    );
}

#[test]
fn utf32_string_set_is_a_partial_write() {
    let src = "def test() -> () {\n\ts:[]char/utf32 = \"abc\"\n\tt:[]char/utf32 = \"xyz\"\n\tx:int64 = 0\n\tstring/_set(0, \"q\") -> s\n\tu:[]char/utf32 = t\n\tt = \"mno\"\n\taccumulate(1) -> x\n\t_println(u)\n}\n";
    assert_eq!(
        verdicts(src, &["test"]),
        ["CONDITIONALLY_RESUMABLE:3<-entry,6<-entry"]
    );
}


#[test]
fn listat_absent_entry_is_no_kill() {
    let src = "def f(*[]char/utf8 #directory/*) -> (*bool #out) {\n\tname:[]char/utf8 = \"init\"\n\tx:int64 = 0\n\tkvspace/_listat(*directory, 99) -> name\n\tu:[]char/utf8 = name\n\tname = \"zzzz\"\n\taccumulate(1) -> x\n\tu == \"init\" -> *out\n}\nlib caller/ {\n\tf(/tmp/rc_dir) -> r:bool\n\tif (r) {\n\t\t_println(\"u is init (correct)\")\n\t} else {\n\t\t_println(\"u is NOT init (wrong)\")\n\t}\n}\n";
    assert_eq!(
        verdicts(src, &["f"]),
        ["CONDITIONALLY_RESUMABLE:2<-0,5<-caller"]
    );
}


#[test]
fn element_load_into_utf8_char_is_partial() {
    let src = "def test() -> () {\n\ta1:char/utf8 = 'a'\n\ta2:char/utf8 = 'b'\n\tarr:[2]char/utf8 = [a1, a2]\n\te1:char/utf8 = '\u{e9}'\n\tn1:char/utf8 = '\u{f1}'\n\tc:char/utf8 = e1\n\tc = arr[0]\n\td:char/utf8 = c\n\tc = n1\n\td = d\n}\n";
    assert_eq!(
        verdicts(src, &["test"]),
        ["CONDITIONALLY_RESUMABLE:6<-entry"]
    );
}

#[test]
fn member_write_through_write_param_reads_it() {
    let src = "def g() -> (*'[]char/utf8'int64 #r) {\n\t5 -> (*r)/k\n}\ndef f() -> () {\n\tm1/:'[]char/utf8'int64 = {}\n\tv/:'[]char/utf8'int64 = {}\n\tv/ = m1/\n\tx:int64 = 1\n\tg() -> v/\n\tv/:'[]char/utf8'int64 = {}\n\taccumulate(1) -> x\n\t_println(x)\n}\n";
    assert_eq!(
        verdicts(src, &["g", "f"]),
        ["CONDITIONALLY_RESUMABLE:0<-caller", "NOT_RESUMABLE:4:heap"]
    );
}

#[test]
fn unverified_rwkernel_touches_storage() {
    let src = "def _bump() -> () { c = r#\"#include <stdint.h>\nvoid rwkernel_bump(void) {  }\"# }\ndef _bump2(int64 #n) -> () { c = r#\"void rwkernel_bump2(long n) {}\"# }\ndef f() -> () {\n\t_bump()\n\t_bump2(5)\n\t_println(5)\n}\n";
    assert_eq!(verdicts(src, &["f"]), ["NOT_RESUMABLE:0:unverified:_bump"]);
}


#[test]
fn create_resizes_a_slot_an_earlier_copy_stores_into() {
    let src = "lib test/ {\n\tx:int64 = 0\n\ts:[]char/utf8 = \"a\"\n\te1:char/utf8 = 'é'\n\tc:char/utf8 = e1\n\tc = string/_char(s, 0)\n\taccumulate(1) -> x\n\tx -> /tmp/reve_x\n\tc -> /tmp/reve_c\n}\n";
    assert_eq!(
        verdicts(src, &["test/init"]),

        ["NOT_RESUMABLE:5:/tmp/reve_c"]
    );
}

#[test]
fn reject_slice_into_its_source() {
    let src = "lib test/ {\n\ts:[]char/utf8 = \"abc\"\n\ts = string/_slice(s, 0, 2)\n\ts -> /tmp/reve_s\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("both input and output"));
}

#[test]
fn pointer_copy_then_address_of_resizes() {
    let src = "lib test/ {\n\tx:int64 = 0\n\ta:int64 = 1\n\tbbbbbbbb:int64 = 2\n\tvthread/_abskey(a) -> q:*int64\n\tp:*int64 = q\n\tvthread/_abskey(bbbbbbbb) -> p\n\taccumulate(1) -> x\n\tx -> /tmp/reve_x\n}\n";
    assert_eq!(
        verdicts(src, &["test/init"]),
        ["NOT_RESUMABLE:6:/tmp/reve_x"]
    );
}

#[test]
fn callee_store_into_write_param_needs_its_size() {
    let src = "def g() -> (*[]char/utf8 #r) {\n\tt:[]char/utf8 = \"abc\"\n\tt -> *r\n}\nlib test/ {\n\ts:[]char/utf8 = \"abc\"\n\tv:[]char/utf8 = string/_slice(s, 0, 12)\n\tx:int64 = 0\n\tg() -> v\n\tv = string/_slice(s, 0, 2)\n\taccumulate(1) -> x\n\tx -> /tmp/reve_x\n\tv -> /tmp/reve_v\n}\n";
    assert_eq!(
        verdicts(src, &["g", "test/init"]),
        ["ALWAYS_RESUMABLE", "CONDITIONALLY_RESUMABLE:5<-1"]
    );
}

#[test]
fn inplace_store_into_absolute_key_may_rebind() {
    let h3 = "lib test/ {\n\tb:[]int64 = [7, 8]\n\tc:[]int64 = [4, 5, 6]\n\t/tmp/a:[]int64 = [1, 2, 3]\n\tp:*[]int64 = \"/tmp/a\"\n\tx:int64 = 0\n\tc -> *p\n\tndarray/_copy(b) -> /tmp/a\n\taccumulate(1) -> x\n\tx -> /tmp/x\n}\n";
    assert_eq!(verdicts(h3, &["test/init"]), ["NOT_RESUMABLE:7:/tmp/a"]);
}

#[test]
fn char_slot_may_hold_text() {
    let src = "lib test/ {\n\ts:[]char/utf32 = \"abcdef\"\n\tc:char/utf32 = 'a'\n\tx:int64 = 0\n\tc2:char/utf32 = 'b'\n\tc2 -> c\n\tstring/_slice(s, 0, 2) -> c\n\taccumulate(1) -> x\n\tx -> /tmp/x\n\tc -> /tmp/c\n}\n";
    assert_eq!(
        verdicts(src, &["test/init"]),
        ["NOT_RESUMABLE:6:/tmp/c"]
    );
}
