pub mod support;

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
    support::load_print(&mut kv);
    support::load_signatures(&mut kv, &["ndarray/_set", "ndarray/_copy"]);
    for signature in [
        "def kvspace/_listat([]char/utf8, int64) -> ([]char/utf8)",
        "def random/_intn(int64) -> (uint64)",
        "def string/_char([]char/utf8, int64) -> (char/utf8)",
        "def string/_set(int64, []char/utf32) -> ([]char/utf32)",
        "def string/_slice([]char/utf8|[]char/utf32, int64, int64) -> ([]char/utf8|char/utf32)",
        "def vthread/_create([]char/utf32) -> (char/utf8)",
    ] {
        support::declare(&mut kv, signature);
    }
    let increment = "def accumulate(*int64 #amount) -> (*int64 #target) {\n*target = *target + *amount\n}\n";
    compile(&mut kv, &format!("{increment}{src}")).unwrap();
    names
        .iter()
        .map(|n| kvkind::value_string(&kv.get_one(&format!("/lib/{n}/\u{2025}crash_resume"))))
        .collect()
}

#[test]
fn stored_wrappers_follow_only_single_acyclic_calls() {
    let dir = TempDirectory::new("stored_wrappers");
    let mut library = Kv::conn(&dir.dsn());
    init_dirs(&mut library).unwrap();
    support::load_print(&mut library);
    compile(&mut library, "def show() -> () { println(1) }
def repeat() -> () { show()\nshow() }
def cycle() -> () { cycle() }").unwrap();
    for (name, expected) in [
        ("show", "ALWAYS_RESUMABLE"),
        ("repeat", "NOT_RESUMABLE:0:callee:repeat"),
        ("cycle", "NOT_RESUMABLE:0:callee:cycle"),
    ] {
        compile(&mut library, &format!("def call_{name}() -> () {{ {name}() }}")).unwrap();
        let verdict = library.get_one(&format!("/lib/call_{name}/‥crash_resume"));
        assert_eq!(kvkind::value_string(&verdict), expected);
    }
}

#[test]
fn vthread_ops_are_never_replayed() {
    let src = "def greet() -> () {\n\treturn\n}\ndef test() -> () {\n\tx:int64 = 0\n\tname:[]char/utf32 = \"greet\"\n\tvthread/_call(name)\n\taccumulate(1) -> (x)\n}\ndef test2() -> () {\n\tx:int64 = 0\n\tvid:char/utf8 = vthread/_create(\"greet\")\n\tvthread/_run(vid)\n\taccumulate(1) -> (x)\n}\n";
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
    let src = "def pick(*uint64 #k) -> (*int64 #x, *int64 #y) {\n\tif (*k == 0) {\n\t\t*x = 1\n\t} else {\n\t\t*y = 1\n\t}\n}\nlib f/ {\n\ta:int64 = 0\n\tb:int64 = 0\n\ts:int64 = 0\n\tk:uint64 = random/_intn(2)\n\ta, b = pick(k)\n\taccumulate(1) -> (s)\n\t/tmp/rev_a_a = a\n\t/tmp/rev_a_b = b\n}\n";
    assert_eq!(
        verdicts(src, &["f/init"]),
        ["NOT_RESUMABLE:5:volatile:random/intn"]
    );
}

#[test]
fn volatile_key_blocks_the_range() {
    let src = "lib f/ {\n\tx:int64 = 0\n\tm/:'uint64'int64 = {}\n\tk:uint64 = random/_intn(100)\n\tm/{k} = 1\n\taccumulate(1) -> (x)\n\t/tmp/rev_a_x = x\n\t/tmp/rev_a_m/ = m/\n}\n";
    assert_eq!(
        verdicts(src, &["f/init"]),
        ["NOT_RESUMABLE:5:volatile:random/intn"]
    );
}

#[test]
fn map_replacement_preserves_external_write_barriers() {
    let src = "lib f/ {\n\tm/:'[]char/utf8'int64 = {}\n\tm/b = 5\n\tx:int64 = 0\n\tm/:'[]char/utf8'int64 = {}\n\tm/b = 8\n\tt:int64 = m/b\n\tm/b = t + 1\n\taccumulate(t) -> (x)\n\t/tmp/rev_a_x = x\n}\n";
    assert_eq!(verdicts(src, &["f/init"]), ["NOT_RESUMABLE:7:/tmp/rev_a_x"]);
}

#[test]
fn member_of_lowering_temp_is_heap() {
    let src = "def Node/ {\n\tv:int64=0\n}\ndef g() -> (*/lib/Node/ #n) {\n\tt:int64 = (*n)/v\n\t(*n)/v = t + 1\n\tt = t + 1\n}\n";
    kvlanglayout::vet(src).unwrap();
}

#[test]
fn container_copy_binds_an_alias() {
    let src = "lib f/ {\n\tm1/:'[]char/utf8'int64 = {}\n\tm1/b = 5\n\tm2/:'[]char/utf8'int64 = {}\n\tm2/ = m1/\n\tx:int64 = 0\n\tt:int64 = m1/b\n\tm2/b = t + 1\n\taccumulate(t) -> (x)\n\t/tmp/rev_a_x = x\n}\n";
    assert_eq!(verdicts(src, &["f/init"]), ["NOT_RESUMABLE:7:/tmp/rev_a_x"]);
}

#[test]
fn map_copy_binds_an_alias() {
    let src = "def P/ {\n\tv:int64=0\n\tw:int64=0\n}\nlib f/ {\n\tm1/:'[]char/utf8'int64 = {}\n\tm2/:'[]char/utf8'int64 = {}\n\tm2/b = 5\n\tx:int64 = 0\n\tm2/ = m1/\n\tt:int64 = m2/b\n\tm2/b = t + 1\n\taccumulate(t) -> (x)\n\tp/:P/ = {}\n\tq/:P/ = {v=1}\n\tp/ = q/\n\t/tmp/rev_a_x = x\n}\n";
    assert_eq!(verdicts(src, &["f/init"]), ["NOT_RESUMABLE:7:/tmp/rev_a_x"]);
}

#[test]
fn string_key_does_not_declare_a_group() {
    let src = "lib f/ {\n\tp:[]char/utf8 = \"/tmp/rev_a_x\"\n\tx:int64 = 0\n\tt:int64 = /tmp/rev_a_x/k\n\tp/k = t + 1\n\taccumulate(t) -> (x)\n\t/tmp/rev_a_out = x\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("undefined container"));
}

#[test]
fn stack_address_rejects_dereferenced_parameter() {
    let src = "def f(*int64 #a) -> () {\n\tp:*int64 = vthread/_abskey(*a)\n\tx:int64 = 0\n\tt:int64 = *a\n\t*p = 5\n\taccumulate(t) -> (x)\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("vthread/_abskey"));
}

#[test]
fn escape_through_callee() {
    let src = "def leak(**int64 #x) -> (**int64 #out) {\n\t*out = *x\n}\ndef f() -> () {\n\tv:int64 = 1\n\toriginal:*int64 = vthread/_abskey(v)\n\tp:*int64 = None\n\tp = leak(original)\n\ts:int64 = 0\n\tt:int64 = v\n\t*p = 5\n\ts = s + t\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("动态路径"));
}

#[test]
fn reject_local_read_write_alias() {
    let src = "def f(*int64 #a) -> (*int64 #r) {\n\t*r = *a\n\tx:int64 = 0\n\tt:int64 = *a\n\t*r = t + 1\n\taccumulate(t) -> (x)\n\tprintln(x)\n}\ndef h() -> () {\n\tv:int64 = 5\n\tv = f(v)\n\tprintln(v)\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("both input and output"));
}

#[test]
fn reject_global_read_write_alias() {
    let src = "def f(*int64 #input) -> (*int64 #result) {\n\t*result = *input + 1\n}\nlib caller/ {\n\t/tmp/rev_a_g = f(/tmp/rev_a_g)\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("both input and output"));
}

#[test]
fn pointer_copy_keeps_kill_of_target() {
    let src = "def f(*int64 #n) -> (*int64 #r) {\n\ts:int64 = 0\n\ti:int64 = 0\n\twhile (i < *n) {\n\t\ti = i + 1\n\t\tif (i == 2) {\n\t\t\tcontinue\n\t\t}\n\t\tif (i == 5) {\n\t\t\tbreak\n\t\t}\n\t\ts = s + i\n\t}\n\t*r = s\n}\ndef g() -> () {\n\tx:int64 = 1\n\tp:*int64 = vthread/_abskey(x)\n\tq:*int64 = p\n\ty:int64 = 0\n\tt:int64 = x\n\t*q = 9\n\taccumulate(t) -> (y)\n\tprintln(y)\n}\n";
    assert_eq!(verdicts(src, &["g"]), ["CONDITIONALLY_RESUMABLE:6<-0"]);
}


#[test]
fn ndarray_set_changes_the_bound_write_key() {
    let src = "def test() -> () {\n\ta:[]int64 = [1, 2, 3]\n\tb:[]int64 = [0, 0, 0]\n\tx:int64 = 0\n\tt:int64 = a[0]\n\ta = ndarray/_set(0, 9)\n\taccumulate(t) -> (x)\n\tprintln(x)\n\tprintln(a)\n\tprintln(b)\n}\n";
    assert_eq!(
        verdicts(src, &["test"]),
        ["CONDITIONALLY_RESUMABLE:4<-entry,5<-entry"]
    );
}

#[test]
fn utf32_string_set_is_a_partial_write() {
    let src = "def test() -> () {\n\ts:[]char/utf32 = \"abc\"\n\tt:[]char/utf32 = \"xyz\"\n\tx:int64 = 0\n\ts = string/_set(0, \"q\")\n\tu:[]char/utf32 = t\n\tt = \"mno\"\n\taccumulate(1) -> (x)\n\tprintln(u)\n}\n";
    assert_eq!(
        verdicts(src, &["test"]),
        ["CONDITIONALLY_RESUMABLE:3<-entry,6<-entry"]
    );
}


#[test]
fn listat_absent_entry_is_no_kill() {
    let src = "def f(*[]char/utf8 #directory/*) -> (*bool #out) {\n\tname:[]char/utf8 = \"init\"\n\tx:int64 = 0\n\tname = kvspace/_listat(*directory, 99)\n\tu:[]char/utf8 = name\n\tname = \"zzzz\"\n\taccumulate(1) -> (x)\n\t*out = u == \"init\"\n}\nlib caller/ {\n\tr:bool = f(/tmp/rc_dir)\n\tif (r) {\n\t\tprintln(\"u is init (correct)\")\n\t} else {\n\t\tprintln(\"u is NOT init (wrong)\")\n\t}\n}\n";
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
    let src = "def g() -> (*'[]char/utf8'int64 #r) {\n\t(*r)/k = 5\n}\ndef f() -> () {\n\tm1/:'[]char/utf8'int64 = {}\n\tv/:'[]char/utf8'int64 = {}\n\tv/ = m1/\n\tx:int64 = 1\n\tv/ = g()\n\tv/:'[]char/utf8'int64 = {}\n\taccumulate(1) -> (x)\n\tprintln(x)\n}\n";
    assert_eq!(
        verdicts(src, &["g", "f"]),
        ["CONDITIONALLY_RESUMABLE:0<-caller", "NOT_RESUMABLE:4:heap"]
    );
}

#[test]
fn unverified_rwkernel_touches_storage() {
    let src = "def f() -> () {\n\t_bump()\n\t_bump2(5)\n\tprintln(5)\n}\n";
    assert_eq!(verdicts(src, &["f"]), ["NOT_RESUMABLE:0:unverified:_bump"]);
}


#[test]
fn create_resizes_a_slot_an_earlier_copy_stores_into() {
    let src = "lib test/ {\n\tx:int64 = 0\n\ts:[]char/utf8 = \"a\"\n\te1:char/utf8 = 'é'\n\tc:char/utf8 = e1\n\tc = string/_char(s, 0)\n\taccumulate(1) -> (x)\n\t/tmp/reve_x = x\n\t/tmp/reve_c = c\n}\n";
    assert_eq!(
        verdicts(src, &["test/init"]),

        ["NOT_RESUMABLE:5:/tmp/reve_c"]
    );
}

#[test]
fn reject_slice_into_its_source() {
    let src = "lib test/ {\n\ts:[]char/utf8 = \"abc\"\n\ts = string/_slice(s, 0, 2)\n\t/tmp/reve_s = s\n}\n";
    assert!(kvlanglayout::vet(src).unwrap_err().contains("both input and output"));
}

#[test]
fn pointer_copy_then_address_of_resizes() {
    let src = "lib test/ {\n\tx:int64 = 0\n\ta:int64 = 1\n\tbbbbbbbb:int64 = 2\n\tq:*int64 = vthread/_abskey(a)\n\tp:*int64 = q\n\tp = vthread/_abskey(bbbbbbbb)\n\taccumulate(1) -> (x)\n\t/tmp/reve_x = x\n}\n";
    assert_eq!(
        verdicts(src, &["test/init"]),
        ["NOT_RESUMABLE:6:/tmp/reve_x"]
    );
}

#[test]
fn callee_store_into_write_param_needs_its_size() {
    let src = "def g() -> (*[]char/utf8 #r) {\n\tt:[]char/utf8 = \"abc\"\n\t*r = t\n}\nlib test/ {\n\ts:[]char/utf8 = \"abc\"\n\tv:[]char/utf8 = string/_slice(s, 0, 12)\n\tx:int64 = 0\n\tv = g()\n\tv = string/_slice(s, 0, 2)\n\taccumulate(1) -> (x)\n\t/tmp/reve_x = x\n\t/tmp/reve_v = v\n}\n";
    assert_eq!(
        verdicts(src, &["g", "test/init"]),
        ["ALWAYS_RESUMABLE", "CONDITIONALLY_RESUMABLE:5<-1"]
    );
}

#[test]
fn read_write_store_into_absolute_key_may_rebind() {
    let h3 = "lib test/ {\n\tb:[]int64 = [7, 8]\n\tc:[]int64 = [4, 5, 6]\n\t/tmp/a:[]int64 = [1, 2, 3]\n\tp:*[]int64 = \"/tmp/a\"\n\tx:int64 = 0\n\t*p = c\n\t/tmp/a = ndarray/_copy(b)\n\taccumulate(1) -> (x)\n\t/tmp/x = x\n}\n";
    assert_eq!(verdicts(h3, &["test/init"]), ["NOT_RESUMABLE:7:/tmp/a"]);
}

#[test]
fn char_slot_may_hold_text() {
    let src = "lib test/ {\n\ts:[]char/utf32 = \"abcdef\"\n\tc:char/utf32 = 'a'\n\tx:int64 = 0\n\tc2:char/utf32 = 'b'\n\tc = c2\n\tc = string/_slice(s, 0, 2)\n\taccumulate(1) -> (x)\n\t/tmp/x = x\n\t/tmp/c = c\n}\n";
    assert_eq!(
        verdicts(src, &["test/init"]),
        ["NOT_RESUMABLE:6:/tmp/c"]
    );
}
