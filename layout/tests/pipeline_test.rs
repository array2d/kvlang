use kvlanglayout::{compile, init_dirs, kvkind, Kv};

fn body(data: &[u8]) -> &[u8] {
    kvkind::body(data)
}

fn sig(data: &[u8]) -> String {
    let b = body(data);
    String::from_utf8_lossy(&b[5.min(b.len())..]).into_owned()
}

struct TempStore(String);

impl Drop for TempStore {
    fn drop(&mut self) {
        kvlanglayout::ffi::remove_test_store(&self.0);
    }
}

fn fresh_kv() -> (TempStore, Kv) {
    static SEQ: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
    let dsn = format!(
        "shm:///tmp/kvlanglayout_test_{}",
        SEQ.fetch_add(1, std::sync::atomic::Ordering::SeqCst)
    );
    kvlanglayout::ffi::remove_test_store(&dsn);

    let store = TempStore(dsn.clone());
    let mut kv = Kv::conn(&dsn);
    init_dirs(&mut kv).unwrap();
    (store, kv)
}

#[test]
fn source_keeps_exact_function_bytes() {
    let (_store, mut kv) = fresh_kv();
    let first = "rwfunc  示例() -> () {\r\n\t_println(\"汉字}\")\r\n}";
    let second = "rwfunc next() -> () { values:[3]int64 = []\n  5 -> values[1]\n}";
    compile(&mut kv, &format!("lib 中文 {{ {first}\n  {second}\n}}\n_println(1)\n")).unwrap();
    assert_eq!(body(&kv.get_one("/lib/中文/示例/.src")), first.as_bytes());
    assert_eq!(body(&kv.get_one("/lib/中文/next/.src")), second.as_bytes());
    assert!(kv.get_one("/lib/init/.src").is_empty());
    assert!(!kv.get_one("/lib/init/.text/[0,0]").is_empty());
}

#[test]
fn unknown_declaration_word_cannot_consume_a_call() {
    assert!(kvlanglayout::vet("unknown _open() -> ()\n").is_err());
    assert!(kvlanglayout::vet("lib storage { unknown _open() }\n").is_err());
}

#[test]
fn instruction_and_function_names_have_distinct_prefixes() {
    let (_store, mut kv) = fresh_kv();
    let error = compile(&mut kv, "rwkernel open() -> ()\n").unwrap_err();
    assert!(error.contains("instruction name must start with _"), "{error}");
    let error = compile(&mut kv, "rwfunc _open() -> () {\nreturn\n}\n").unwrap_err();
    assert!(error.contains("function name must not start with _"), "{error}");
    compile(
        &mut kv,
        "rwkernel _open() -> ()\nrwfunc open() -> () {\n_open()\n}\n",
    )
    .unwrap();
    assert_eq!(kv.langtype_of("/lib/_open"), "def rwkernel");
    assert_eq!(kv.langtype_of("/lib/open/.text/[0,0]"), "rwfunc");
    assert_eq!(kv.langtype_of("/lib/open/.text/[1,0]"), "rwkernel");
    compile(&mut kv, "lib storage { rwkernel _read() -> () }\n").unwrap();
    assert_eq!(kv.langtype_of("/lib/storage/_read"), "def rwkernel");
    compile(&mut kv, "rwfunc reader() -> () {\nstorage/read()\n}\n").unwrap();
    assert_eq!(kv.langtype_of("/lib/reader/.text/[1,0]"), "rwfunc");
    assert_eq!(sig(&kv.get_one("/lib/reader/.text/[1,0]")), "storage/read");
    compile(
        &mut kv,
        "rwfunc new() -> () {\nstorage/_read()\nopen()\n_println(1)\n}\n",
    )
    .unwrap();
    let error = compile(&mut kv, "rwfunc old_output() -> () {\nprintln(1)\n}\n").unwrap_err();
    assert!(error.contains("未定义函数 println"), "{error}");
}

#[test]
fn only_rwfunc_can_have_a_body() {
    for source in [
        "rwkernel _foo() -> () {}\n",
        "lib math { rwkernel _foo() -> ()\n{ return } }\n",
    ] {
        let error = kvlanglayout::vet(source).unwrap_err();
        assert!(error.contains("不能有 kvlang 函数体"), "{error}");
    }
    let (_store, mut library) = fresh_kv();
    compile(&mut library, "rwkernel _foo() -> ()\nrwfunc foo() -> () {\n_foo()\n}\n").unwrap();
    assert_eq!(library.langtype_of("/lib/_foo"), "def rwkernel");
    assert!(library.get_one("/lib/_foo/.text/[0,0]").is_empty());
    assert_eq!(sig(&library.get_one("/lib/foo/.text/[1,0]")), "_foo");
}

#[test]
fn kernel_names_are_independent_of_declarations_and_function_names() {
    let (_store, mut library) = fresh_kv();
    compile(
        &mut library,
        "rwfunc add() -> () {\nreturn\n}\nrwfunc probe() -> () {\nadd()\n_add(1, 2) -> n:int64\n_foo()\nvendor/_future()\nvendor/_other()\n_println(n)\n_print(n)\n_cerr(n)\n}\n",
    ).unwrap();
    for (index, name) in [
        "add", "_add", "_foo", "vendor/_future", "vendor/_other",
        "_println", "_print", "_cerr", "_return",
    ].iter().enumerate() {
        let key = format!("/lib/probe/.text/[{},0]", index + 1);
        assert_eq!(library.langtype_of(&key), if index == 0 { "rwfunc" } else { "rwkernel" });
        assert_eq!(sig(&library.get_one(&key)), *name);
    }
    assert_eq!(sig(&library.get_one("/lib/probe/.text/[6,-1]")), "n\0int64");
}

#[test]
fn replacing_rwfunc_replaces_both_sections() {
    let (_store, mut library) = fresh_kv();
    let source = "lib a {\nrwfunc foo(int64 #x) -> (*int64 #result) {\nx + 1 -> *result\n}\n}\n";
    compile(&mut library, source).unwrap();
    let ctime = |library: &mut Kv| {
        let key = "/lib/a/foo/‥ctime";
        assert_eq!(library.langtype_of(key), "int64");
        i64::from_le_bytes(body(&library.get_one(key)).try_into().unwrap())
    };
    let original = ctime(&mut library);
    assert!(original > 0);
    assert_eq!(library.langtype_of("/lib/a/foo/.param/[0,-1]"), "def langtype");
    assert_eq!(library.langtype_of("/lib/a/foo/.param/[0,1]"), "def langtype");
    assert_eq!(sig(&library.get_one("/lib/a/foo/.text/[1,0]")), "_add");
    assert_eq!(sig(&library.get_one("/lib/a/foo/.text/[2,0]")), "_return");

    compile(&mut library, "lib a {\nrwfunc foo() -> () {\nreturn\n}\n}\n").unwrap();
    assert!(ctime(&mut library) > original);
    assert!(library.list("/lib/a/foo/.param/", false, false).is_empty());
    assert_eq!(body(&library.get_one("/lib/a/foo/.text/[0,0]")), &[0; 5]);
    assert_eq!(sig(&library.get_one("/lib/a/foo/.text/[1,0]")), "_return");
    assert!(library.get_one("/lib/a/foo/.text/[2,0]").is_empty());
    let source = kvkind::value_string(&library.get_one("/lib/a/foo/.src"));
    assert!(source.contains("foo()") && !source.contains("result"), "{source}");
    library.del_tree("/lib/a/foo").unwrap();
    assert!(library.get_one("/lib/a/foo/.src").is_empty());
}

#[test]
fn compile_simple_func() {
    let (_store, mut kv) = fresh_kv();
    let src = "rwfunc sum(*int64 #A, *int64 #B) -> (*int64 #C) {\n    *A + *B -> *C\n}\n";
    compile(&mut kv, src).unwrap();

    let children = kv.list("/lib/sum/", false, false);
    assert!(!children.iter().any(|name| name.starts_with('[')));
    assert!(kv.get_one("/lib/sum.[0,-1]").is_empty());
    let sig_key = "/lib/sum/.text/[0,0]";
    let sig_val = kv.get_one(sig_key);
    assert_eq!(kvkind::kind(&sig_val, &kv.langtype_of(sig_key)), "rwfunc");
    assert_eq!(body(&sig_val).len(), 5);
    let b = body(&sig_val);
    assert_eq!(kvkind::rwfunc_num_reads(b), 2);
    assert_eq!(kvkind::rwfunc_num_writes(b), 1);
    let types: Vec<String> = ["[0,-1]", "[0,-2]", "[0,1]"]
        .iter()
        .map(|k| {
            kvkind::def_param_full(&kv.get_one(&format!("/lib/sum/.param/{k}")))
                .unwrap()
                .0
        })
        .collect();
    assert_eq!(types, vec!["int64", "int64", "int64"]);

    let op_key = "/lib/sum/.text/[3,0]";
    let op = kv.get_one(op_key);
    assert_eq!(kvkind::kind(&op, &kv.langtype_of(op_key)), "rwkernel");
    assert_eq!(sig(&op), "_add");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/[3,-1]")), "_1\0int64");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/[3,-2]")), "_2\0int64");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/[3,1]")), "*[0,1]\0int64");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/[1,-1]")), "*[0,-1]\0int64");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/[2,-1]")), "*[0,-2]\0int64");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/[4,0]")), "_return");

    let src_key = "/lib/sum/.src";
    assert_eq!(kv.langtype_of(src_key), "[]char/utf8");
    assert!(kv.get_one("/lib/sum.src").is_empty());
    let reconstructed = kvlanglayout::printlib(&mut kv, "/lib/sum");
    assert!(!reconstructed.contains(".src"));
    kv.del(src_key).unwrap();
    assert_eq!(kvlanglayout::printlib(&mut kv, "/lib/sum"), reconstructed);
}

#[test]
fn compile_string_literal_and_lib() {
    let (_store, mut kv) = fresh_kv();
    let src = "lib p { rwfunc hi() -> () {\n    \"hello\" -> _\n} }\n";
    compile(&mut kv, src).unwrap();

    let sig_key = "/lib/p/hi/.text/[0,0]";
    let sig_val = kv.get_one(sig_key);
    assert_eq!(kvkind::kind(&sig_val, &kv.langtype_of(sig_key)), "rwfunc");

    let r_key = "/lib/p/hi/.text/[1,-1]";
    let r = kv.get_one(r_key);
    assert_eq!(kvkind::kind(&r, &kv.langtype_of(r_key)), "char/utf32");
    let b = body(&r);
    let s: String = b
        .chunks_exact(4)
        .map(|c| char::from_u32(u32::from_le_bytes([c[0], c[1], c[2], c[3]])).unwrap_or('\u{FFFD}'))
        .collect();
    assert_eq!(s, "hello");
}

#[test]
fn compile_multiline_string_literal() {
    let (_store, mut kv) = fresh_kv();
    let src = "lib m { rwfunc ml() -> () {\n    r#\"hello\nworld\"# -> _\n} }\n";
    compile(&mut kv, src).unwrap();

    let r_key = "/lib/m/ml/.text/[1,-1]";
    let r = kv.get_one(r_key);
    assert_eq!(kvkind::kind(&r, &kv.langtype_of(r_key)), "char/utf32");
    let b = body(&r);
    let s: String = b
        .chunks_exact(4)
        .map(|c| char::from_u32(u32::from_le_bytes([c[0], c[1], c[2], c[3]])).unwrap_or('\u{FFFD}'))
        .collect();
    assert_eq!(s, "hello\nworld");
}

#[test]
fn compile_control_flow_is_single_plane() {
    let (_store, mut kv) = fresh_kv();
    let src = "rwfunc f(*int64 #X) -> (*int64 #Y) {\n    if (*X > 0) {\n        *X -> *Y\n    } else {\n        0 -> *Y\n    }\n}\n";
    compile(&mut kv, src).unwrap();

    let sig_key = "/lib/f/.text/[0,0]";
    let sig_val = kv.get_one(sig_key);
    assert_eq!(kvkind::kind(&sig_val, &kv.langtype_of(sig_key)), "rwfunc");
    let children = kv.list("/lib/f/.text/", false, false);
    let old_scope = children.iter().any(|c| {
        let b = c.trim_end_matches('/');
        b.contains("_if_") || b.contains("_then_") || b.contains("_else_") || b.contains("_merge_")
    });
    assert!(!old_scope, "scope keys still present: {children:?}");
    let labels = kv.list("/lib/f/\u{2025}labels/", false, false);
    assert!(!labels.is_empty(), "missing ‥labels: {children:?}");
    let if_name = labels
        .iter()
        .map(|c| c.trim_end_matches('/'))
        .find(|c| c.contains("_if_"));
    assert!(if_name.is_some(), "‥labels={labels:?}");
    let if_key = format!("/lib/f/\u{2025}labels/{}", if_name.unwrap());
    let if_irseq = kv.get_one(&if_key);
    assert_eq!(
        kvkind::kind(&if_irseq, &kv.langtype_of(&if_key)),
        "int64",
        "label kind={} labels={labels:?}",
        kvkind::display(&if_irseq, &kv.langtype_of(&if_key))
    );

    let goto_op = kv.get_one("/lib/f/.text/[1,0]");
    assert_eq!(sig(&goto_op), "_goto");
    let tgt_key = "/lib/f/.text/[1,-1]";
    let tgt = kv.get_one(tgt_key);
    assert_eq!(
        kvkind::kind(&tgt, &kv.langtype_of(tgt_key)),
        "int64",
        "goto target {}",
        kvkind::display(&tgt, &kv.langtype_of(tgt_key))
    );
}

#[test]
fn compile_while_goto_targets_are_int64() {
    let (_store, mut kv) = fresh_kv();
    let src = "rwfunc sum_to(*int64 #n) -> (inplace *int64 #acc) {\n    0 -> *acc\n    i:int64 = 1\n    while (i <= *n) {\n        *acc + i -> *acc\n        i + 1 -> i\n    }\n}\n";
    compile(&mut kv, src).unwrap();
    let children = kv.list("/lib/sum_to/.text/", false, false);
    assert!(
        !children
            .iter()
            .any(|c| c.contains("_while_") || c.contains("_do_")),
        "while still has scope keys: {children:?}"
    );
    let mut saw_int_goto = false;
    for c in &children {
        let t = c.trim_end_matches('/');
        if !t.starts_with('[') || !t.ends_with(",0]") {
            continue;
        }
        if sig(&kv.get_one(&format!("/lib/sum_to/.text/{t}"))) != "_goto" {
            continue;
        }
        let row: i32 = t
            .trim_start_matches('[')
            .split(',')
            .next()
            .unwrap()
            .parse()
            .unwrap();
        let tgt_key = format!("/lib/sum_to/.text/[{row},-1]");
        let tgt = kv.get_one(&tgt_key);
        assert_eq!(kvkind::kind(&tgt, &kv.langtype_of(&tgt_key)), "int64");
        saw_int_goto = true;
    }
    assert!(saw_int_goto, "no goto found in {children:?}");
}
