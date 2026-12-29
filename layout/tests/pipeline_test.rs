use kvlanglayout::{compile, init_dirs, kvkind, Kv};

fn body(data: &[u8]) -> &[u8] {
    kvkind::body(data)
}

fn sig(data: &[u8]) -> String {
    kvkind::slot_text(body(data))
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
fn coordinates_are_single_typed_segments() {
    use kvspace::{binary_path, path_from_binary, Array, KVSpace};

    let (store, mut library) = fresh_kv();
    compile(&mut library, "def copy(*int64 #value) -> (*int64 #out) { *value -> *out }\n").unwrap();
    let space = KVSpace::connect(&store.0).unwrap();
    for (table, row, column) in [(".text", 0, 0), (".text", 1, -1), (".text", 1, 1), (".param", 0, -1), (".param", 0, 1)] {
        let directory = format!("/lib/copy/{table}/");
        let anchor = space.anchor_of(&directory).unwrap();
        let strict = format!("{directory}@[2]int32:{row},{column}");
        let bytes = binary_path(&strict).unwrap();
        assert_eq!(path_from_binary(&bytes), strict);
        let value = space.get_array(&anchor, Array::Int32(&[row, column])).unwrap().unwrap();
        assert_eq!(value, library.get_one(&strict));
        assert!(space.get_array(&anchor, Array::Int64(&[row as i64, column as i64])).unwrap().is_none());
        assert!(space.get_array(&anchor, Array::Int32(&[row])).unwrap().is_none());
        let string = format!("{directory}[{row},{column}]");
        assert!(library.get_one(&string).is_empty());
        kvlanglayout::ffi::new_int64(&mut library, &string, 42, "int64").unwrap();
        library.mkindex(&format!("{strict}/")).unwrap();
        let names = library.list(&directory, false, false);
        for name in [&string, &strict, &format!("{strict}/")] {
            assert!(names.iter().any(|item| item == &name[directory.len()..]));
        }
        assert_eq!(value, library.get_one(&strict));
        assert_eq!(body(&library.get_one(&string)), &42i64.to_le_bytes());
    }
}

#[test]
fn source_keeps_exact_function_bytes() {
    let (_store, mut kv) = fresh_kv();
    let first = "def  示例() -> () {\r\n\t_println(\"汉字}\")\r\n}";
    let second = "def next() -> () { values:[3]int64 = []\n  5 -> values[1]\n}";
    compile(&mut kv, &format!("lib 中文 {{ {first}\n  {second}\n}}\n_println(1)\n")).unwrap();
    assert_eq!(body(&kv.get_one("/lib/中文/示例/.src")), first.as_bytes());
    assert_eq!(body(&kv.get_one("/lib/中文/next/.src")), second.as_bytes());
    assert!(kv.get_one("/lib/init/.src").is_empty());
    assert!(!kv.get_one("/lib/init/.text/@[2]int32:0,0").is_empty());
}

#[test]
fn unknown_declaration_word_cannot_consume_a_call() {
    assert!(kvlanglayout::vet("unknown _open() -> ()\n").is_err());
    assert!(kvlanglayout::vet("lib storage { unknown _open() }\n").is_err());
}

#[test]
fn instruction_and_function_names_have_distinct_prefixes() {
    let (_store, mut kv) = fresh_kv();
    for invalid in ["rwfunc open() -> () {}", "rwkernel _open() -> ()", "def rwfunc open() -> () {}", "def rwkernel _open() -> ()", "def _() -> () {}", "def _open() -> () on cpu { return }", "def _open() -> () on cpu"] {
        assert!(compile(&mut kv, invalid).is_err(), "{invalid}");
    }
    compile(
        &mut kv,
        "def _open() -> () on cpu { c = r#\"#include <stdint.h>\nvoid rwkernel_open(void) {  }\"# }\ndef open() -> () {\n_open()\n}\n",
    )
    .unwrap();
    assert_eq!(kv.langtype_of("/lib/_open"), "def rwkernel");
    assert_eq!(kv.langtype_of("/lib/open/.text/@[2]int32:0,0"), "rwfunc");
    assert_eq!(kv.langtype_of("/lib/open/.text/@[2]int32:1,0"), "rwkernel");
    compile(&mut kv, "lib storage { def _read() -> () on cpu { c = r#\"#include <stdint.h>\nvoid rwkernel_read(void) {  }\"# } }\n").unwrap();
    assert_eq!(kv.langtype_of("/lib/storage/_read"), "def rwkernel");
    let reader = "def reader() -> () {\nstorage/read()\n}\n";
    assert!(compile(&mut kv, reader).unwrap_err().contains("未定义函数 storage/read"));
    compile(&mut kv, "lib storage { def read() -> () {} }\n").unwrap();
    compile(&mut kv, reader).unwrap();
    assert_eq!(kv.langtype_of("/lib/reader/.text/@[2]int32:1,0"), "rwfunc");
    assert_eq!(sig(&kv.get_one("/lib/reader/.text/@[2]int32:1,0")), "storage/read");
    compile(
        &mut kv,
        "def new() -> () {\nstorage/_read()\nopen()\n_println(1)\n}\n",
    )
    .unwrap();
    let error = compile(&mut kv, "def old_output() -> () {\nprintln(1)\n}\n").unwrap_err();
    assert!(error.contains("未定义函数 println"), "{error}");
}

#[test]
fn only_rwfunc_can_have_a_body() {
    for source in [
        "def _foo() -> () on cpu {}\n",
        "lib math { def _foo() -> () on cpu\n{ return } }\n",
    ] {
        let error = kvlanglayout::vet(source).unwrap_err();
        assert!(error.contains("只允许登记实现"), "{error}");
    }
    let (_store, mut library) = fresh_kv();
    compile(&mut library, "def _foo() -> () on cpu { c = r#\"#include <stdint.h>\nvoid rwkernel_foo(void) {  }\"# }\ndef foo() -> () {\n_foo()\n}\n").unwrap();
    assert_eq!(library.langtype_of("/lib/_foo"), "def rwkernel");
    assert!(library.get_one("/lib/_foo/.text/@[2]int32:0,0").is_empty());
    assert_eq!(sig(&library.get_one("/lib/foo/.text/@[2]int32:1,0")), "_foo");
}

#[test]
fn kernel_names_are_independent_of_declarations_and_function_names() {
    let (_store, mut library) = fresh_kv();
    compile(
        &mut library,
        "def add() -> () {\nreturn\n}\ndef probe() -> () {\nadd()\n_add(1, 2) -> n:int64\n_foo()\nvendor/_future()\nvendor/_other()\n_println(n)\n_print(n)\n_cerr(n)\n}\n",
    ).unwrap();
    for (index, name) in [
        "add", "_add", "_foo", "vendor/_future", "vendor/_other",
        "_println", "_print", "_cerr", "_return",
    ].iter().enumerate() {
        let key = format!("/lib/probe/.text/@[2]int32:{},0", index + 1);
        assert_eq!(library.langtype_of(&key), if index == 0 { "rwfunc" } else { "rwkernel" });
        assert_eq!(sig(&library.get_one(&key)), *name);
    }
    assert_eq!(sig(&library.get_one("/lib/probe/.text/@[2]int32:6,-1")), "n\0int64");
}

#[test]
fn replacing_rwfunc_replaces_both_sections() {
    let (_store, mut library) = fresh_kv();
    kvlanglayout::ffi::new_int64(&mut library, "/lib/a/foo", 42, "int64").unwrap();
    let source = "lib a {\ndef foo(*int64 #x) -> (*int64 #result) {\n*x + 1 -> *result\n}\n}\n";
    compile(&mut library, source).unwrap();
    let ctime = |library: &mut Kv| {
        let key = "/lib/a/foo/‥ctime";
        assert_eq!(library.langtype_of(key), "int64");
        i64::from_le_bytes(body(&library.get_one(key)).try_into().unwrap())
    };
    let original = ctime(&mut library);
    assert!(original > 0);
    assert_eq!(library.langtype_of("/lib/a/foo/.param/@[2]int32:0,-1"), "def langtype");
    assert_eq!(library.langtype_of("/lib/a/foo/.param/@[2]int32:0,1"), "def langtype");
    assert_eq!(sig(&library.get_one("/lib/a/foo/.text/@[2]int32:1,0")), "_add");
    assert_eq!(sig(&library.get_one("/lib/a/foo/.text/@[2]int32:2,0")), "_return");

    compile(&mut library, "lib a {\ndef foo() -> () {\nreturn\n}\n}\n").unwrap();
    assert!(ctime(&mut library) > original);
    assert!(library.list("/lib/a/foo/.param/", false, false).is_empty());
    assert_eq!(body(&library.get_one("/lib/a/foo/.text/@[2]int32:0,0")), &[0; 5]);
    assert_eq!(sig(&library.get_one("/lib/a/foo/.text/@[2]int32:1,0")), "_return");
    assert!(library.get_one("/lib/a/foo/.text/@[2]int32:2,0").is_empty());
    let source = kvkind::value_string(&library.get_one("/lib/a/foo/.src"));
    assert!(source.contains("foo()") && !source.contains("result"), "{source}");
    assert_eq!(body(&library.get_one("/lib/a/foo")), 42i64.to_le_bytes());
    assert!(library.del_tree("/lib/a/foo").is_err());
    assert!(ctime(&mut library) > original);
    library.del_tree("/lib/a/foo/").unwrap();
    assert!(library.get_one("/lib/a/foo/.src").is_empty());
    assert_eq!(body(&library.get_one("/lib/a/foo")), 42i64.to_le_bytes());
}

#[test]
fn repeated_layout_rebuilds_only_incomplete_or_changed_functions() {
    let (_store, mut library) = fresh_kv();
    let source = "def read(*int64 #x) -> (*int64 #out) { *x + 1 -> *out }\ndef test() -> () { read(8) -> x:int64 }";
    compile(&mut library, source).unwrap();
    let created = |kv: &Kv, name: &str| kv.get_one(&format!("/lib/{name}/‥ctime"));
    let test = created(&library, "test");
    let function = created(&library, "read");
    compile(&mut library, &source.replace("+ 1", "+ 2")).unwrap();
    assert_eq!(created(&library, "test"), test);
    assert_ne!(created(&library, "read"), function);
    for key in [".param/@[2]int32:0,-1", ".text/@[2]int32:1,0", ".src"] {
        let path = format!("/lib/read/{key}");
        let original = library.get_one(&path);
        let previous = created(&library, "read");
        library.del(&path).unwrap();
        compile(&mut library, &source.replace("+ 1", "+ 2")).unwrap();
        assert_eq!(library.get_one(&path), original);
        assert_ne!(created(&library, "read"), previous);
        assert_eq!(created(&library, "test"), test);
    }
    let previous = created(&library, "read");
    library.del_tree("/lib/read/.text/").unwrap();
    compile(&mut library, &source.replace("+ 1", "+ 2")).unwrap();
    assert_ne!(created(&library, "read"), previous);
    assert_eq!(sig(&library.get_one("/lib/read/.text/@[2]int32:1,0")), "_add");
    assert_eq!(created(&library, "test"), test);
}

#[test]
fn compile_simple_func() {
    let (_store, mut kv) = fresh_kv();
    let src = "def sum(*int64 #A, *int64 #B) -> (*int64 #C) {\n    *A + *B -> *C\n}\n";
    compile(&mut kv, src).unwrap();

    let children = kv.list("/lib/sum/", false, false);
    assert!(!children.iter().any(|name| name.starts_with("@[2]int32:")));
    assert!(kv.get_one("/lib/sum.[0,-1]").is_empty());
    let sig_key = "/lib/sum/.text/@[2]int32:0,0";
    let sig_val = kv.get_one(sig_key);
    assert_eq!(kvkind::kind(&sig_val, &kv.langtype_of(sig_key)), "rwfunc");
    assert_eq!(body(&sig_val).len(), 5);
    let b = body(&sig_val);
    assert_eq!(kvkind::rwfunc_num_reads(b), 2);
    assert_eq!(kvkind::rwfunc_num_writes(b), 1);
    let types: Vec<String> = ["@[2]int32:0,-1", "@[2]int32:0,-2", "@[2]int32:0,1"]
        .iter()
        .map(|k| {
            kvkind::def_param_full(&kv.get_one(&format!("/lib/sum/.param/{k}")))
                .unwrap()
                .value_type()
        })
        .collect();
    assert_eq!(types, vec!["int64", "int64", "int64"]);

    let op_key = "/lib/sum/.text/@[2]int32:1,0";
    let op = kv.get_one(op_key);
    assert_eq!(kvkind::kind(&op, &kv.langtype_of(op_key)), "rwkernel");
    assert_eq!(sig(&op), "_add");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/@[2]int32:1,-1")), "*[0,-1]\0int64");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/@[2]int32:1,-2")), "*[0,-2]\0int64");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/@[2]int32:1,1")), "*[0,1]\0int64");
    assert_eq!(sig(&kv.get_one("/lib/sum/.text/@[2]int32:2,0")), "_return");

    let src_key = "/lib/sum/.src";
    assert_eq!(kv.langtype_of(src_key), "[]char/utf8");
    assert!(kv.get_one("/lib/sum.src").is_empty());
    let reconstructed = kvlanglayout::printlib(&mut kv, "/lib/sum");
    assert!(reconstructed.contains(".text/[1,-1] rwkernel:*[0,-1]:int64"));
    assert!(!reconstructed.contains('\0'));
    assert!(!reconstructed.contains("@[2]int32:"));
    assert!(!reconstructed.contains(".src"));
    kv.del(src_key).unwrap();
    assert_eq!(kvlanglayout::printlib(&mut kv, "/lib/sum"), reconstructed);
}

#[test]
fn compile_string_literal_and_lib() {
    let (_store, mut kv) = fresh_kv();
    let src = "lib p { def hi() -> () {\n    \"hello\" -> message:[]char/utf32\n} }\n";
    compile(&mut kv, src).unwrap();

    let sig_key = "/lib/p/hi/.text/@[2]int32:0,0";
    let sig_val = kv.get_one(sig_key);
    assert_eq!(kvkind::kind(&sig_val, &kv.langtype_of(sig_key)), "rwfunc");

    let r_key = "/lib/p/hi/.text/@[2]int32:1,-1";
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
    let src = "lib m { def ml() -> () {\n    r#\"hello\nworld\"# -> message:[]char/utf32\n} }\n";
    compile(&mut kv, src).unwrap();

    let r_key = "/lib/m/ml/.text/@[2]int32:1,-1";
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
    let src = "def f(*int64 #X) -> (*int64 #Y) {\n    if (*X > 0) {\n        *X -> *Y\n    } else {\n        0 -> *Y\n    }\n}\n";
    compile(&mut kv, src).unwrap();

    let sig_key = "/lib/f/.text/@[2]int32:0,0";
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

    let goto_op = kv.get_one("/lib/f/.text/@[2]int32:1,0");
    assert_eq!(sig(&goto_op), "_goto");
    let tgt_key = "/lib/f/.text/@[2]int32:1,-1";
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
    let src = "def sum_to(*int64 #n) -> (inplace *int64 #acc) {\n    0 -> *acc\n    i:int64 = 1\n    while (i <= *n) {\n        *acc + i -> *acc\n        i + 1 -> i\n    }\n}\n";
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
        if !t.starts_with("@[2]int32:") || !t.ends_with(",0") {
            continue;
        }
        if sig(&kv.get_one(&format!("/lib/sum_to/.text/{t}"))) != "_goto" {
            continue;
        }
        let row: i32 = t
            .trim_start_matches("@[2]int32:")
            .split(',')
            .next()
            .unwrap()
            .parse()
            .unwrap();
        let tgt_key = format!("/lib/sum_to/.text/@[2]int32:{row},-1");
        let tgt = kv.get_one(&tgt_key);
        assert_eq!(kvkind::kind(&tgt, &kv.langtype_of(&tgt_key)), "int64");
        saw_int_goto = true;
    }
    assert!(saw_int_goto, "no goto found in {children:?}");
}

#[test]
fn inline_cuda_uses_the_declared_language_and_retires_its_binary() {
    let (_store, mut library) = fresh_kv();
    let source = r##"def tensor/_fill(float64 #value) -> ([4]float64 #output) on gpu/nvidia {
        cuda = r#"extern "C" __global__ void _fill(double value, double *output) {
    if (threadIdx.x < 4) output[threadIdx.x] = value;
}
"#
    }"##;
    compile(&mut library, source).unwrap();
    let root = "/lib/tensor/_fill";
    let entry = format!("{root}/.src/gpu/nvidia/cuda/fill.cu");
    let timestamp = format!("{root}/.implementation/gpu/nvidia/cuda/‥ctime");
    let selector = format!("{root}/.isa");
    assert_eq!(body(&library.get_one(&entry)), source.split("r#\"").nth(1).unwrap().split("\"#").next().unwrap().as_bytes());
    assert_eq!(body(&library.get_one(&format!("{root}/.implementation/gpu/nvidia/cuda/compiler"))), b"nvcc");
    assert_eq!(body(&library.get_one(&format!("{root}/.implementation/gpu/nvidia/cuda/origin"))), b"inline");
    assert!(library.get_one(&selector).is_empty());
    assert!(library.get_one(&format!("{root}/.src/cpu/c/fill.c")).is_empty());
    let first = library.get_one(&timestamp);
    kvlanglayout::ffi::new_char_byte(&mut library, &selector, b"gpu/nvidia/turing/sm_75", "[]char/utf8").unwrap();
    compile(&mut library, source).unwrap();
    assert_eq!(library.get_one(&timestamp), first);
    assert!(!library.get_one(&selector).is_empty());
    compile(&mut library, &source.replace("= value;", "= value * 2;")).unwrap();
    assert_ne!(library.get_one(&timestamp), first);
    assert!(library.get_one(&selector).is_empty());
    for invalid in ["metal = r#\"code\"#", "cuda = \"code\"", "cuda = r#\"\"#"] {
        assert!(kvlanglayout::vet(&format!("def _invalid() -> () on gpu/nvidia {{ {invalid} }}")).is_err());
    }
}

#[test]
fn inline_source_and_parameter_flags_are_independent() {
    let (_store, mut library) = fresh_kv();
    let source = r##"def math/_update(optional int64 #delta) -> (optional inplace int64 #total) on cpu {
    c = r#"void rwkernel_update(long delta, long *total) { *total += delta; }"#
}"##;
    compile(&mut library, source).unwrap();
    let entry = "/lib/math/_update/.src/cpu/c/update.c";
    assert_eq!(body(&library.get_one(entry)), b"void rwkernel_update(long delta, long *total) { *total += delta; }");
    for suffix in [".def", ".isa", ".text/@[2]int32:0,0", ".src/cpu/c/_update.c"] {
        assert!(library.get_one(&format!("/lib/math/_update/{suffix}")).is_empty());
    }
    for (column, name, inplace) in [(-1, "delta", false), (1, "total", true)] {
        let wire = library.get_one(&format!("/lib/math/_update/.param/@[2]int32:0,{column}"));
        let parameter = kvkind::def_param_full(&wire).unwrap();
        assert_eq!(parameter.name, name);
        assert_eq!(parameter.inplace, inplace);
        assert!(parameter.optional);
    }
    assert!(compile(&mut library, &source.replace("optional inplace", "inplace")).is_err());
    library.del(entry).unwrap();
    let printed = kvlanglayout::printlib(&mut library, "/lib");
    assert!(printed.contains("def math/_update(optional int64 #delta) -> (optional inplace int64 #total) on cpu"), "{printed}");
}

#[test]
fn new_layout_revokes_only_its_own_compiled_definition() {
    let (_store, mut library) = fresh_kv();
    let source = "def math/increment(*int64 #value) -> (*int64 #result) { *value + 1 -> *result }";
    compile(&mut library, source).unwrap();
    kvlanglayout::code::publish_definition(&mut library, "math/_increment", "math/increment").unwrap();
    assert!(library.get_one("/lib/math/_increment/.isa").is_empty());
    kvlanglayout::ffi::new_char_byte(&mut library, "/lib/math/_increment/.isa", b"cpu/arm/aarch64", "[]char/utf8").unwrap();
    let creation = library.get_one("/lib/math/increment/‥ctime");
    compile(&mut library, source).unwrap();
    assert_eq!(library.get_one("/lib/math/increment/‥ctime"), creation);
    assert_eq!(body(&library.get_one("/lib/math/_increment/.isa")), b"cpu/arm/aarch64");
    for column in [-1, 1] {
        let wire = library.get_one(&format!("/lib/math/_increment/.param/@[2]int32:0,{column}"));
        let parameter = kvkind::def_param_full(&wire).unwrap();
        assert!(parameter.by_ref.is_empty());
        assert_eq!(parameter.ty, "int64");
    }
    compile(&mut library, &source.replace("+ 1", "+ 2")).unwrap();
    assert!(library.get_one("/lib/math/_increment").is_empty());
    assert!(library.get_one("/lib/math/_increment/.isa").is_empty());
    assert!(library.get_one("/lib/math/_increment/.param/@[2]int32:0,-1").is_empty());
}
