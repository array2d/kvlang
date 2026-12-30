use kvlanglayout::{compile, init_dirs, kvkind, vet, vet_with_store, Kv};
use std::process::Command;

struct TempStore(String);

impl Drop for TempStore {
    fn drop(&mut self) {
        kvlanglayout::ffi::remove_test_store(&self.0);
    }
}

fn fresh_kv(tag: &str) -> (TempStore, Kv) {
    let dsn = kvlanglayout::ffi::test_dsn(&format!("pathlit_{tag}"));
    let store = TempStore(dsn.clone());
    kvlanglayout::ffi::remove_test_store(&dsn);

    let mut kv = Kv::conn(&dsn);
    init_dirs(&mut kv).unwrap();
    (store, kv)
}

fn slot_text(kv: &mut Kv, key: &str) -> String {
    kvkind::slot_text(kvkind::body(&kv.get_one(key)))
}

#[test]
fn unquoted_path_write_is_kept() {
    let (_store, mut kv) = fresh_kv("unquoted");
    compile(&mut kv, "42 -> /tmp/pathlit/a\n").unwrap();
    let text = slot_text(&mut kv, "/lib/init/.text/@[2]int32:1,1");
    assert!(text.starts_with("/tmp/pathlit/a"), "写槽应是路径：{text:?}");
}

#[test]
fn only_generated_initializers_bind_absolute_paths() {
    let (_store, mut kv) = fresh_kv("initializer");
    let source = "lib setup/ { /data/left:int64 = 1 }\n/data/right:int64 = 2\n";
    compile(&mut kv, source).unwrap();
    for name in ["init", "setup/init"] {
        let header = kv.get_one(&format!("/lib/{name}/.text/@[2]int32:0,0"));
        assert_eq!(kvkind::body(&header), &[0, 0, 0, 0, 4]);
        let caller = format!("def caller() -> () {{ {name}() }}");
        assert!(vet(&format!("{source}{caller}")).is_err());
        assert!(compile(&mut kv, &caller).is_err());
    }
    compile(&mut kv, "def init() -> () { local:int64 = 1 }").unwrap();
    assert_eq!(kvkind::body(&kv.get_one("/lib/init/.text/@[2]int32:0,0")), &[0; 5]);
    compile(&mut kv, "def caller() -> () { init() }").unwrap();
    assert!(compile(&mut kv, "def init() -> () { /data/right:int64 = 3 }").is_err());
}

#[test]
fn quoted_path_in_write_slot_is_rejected() {
    let bin = env!("CARGO_BIN_EXE_kvlanglayout");
    let file = std::env::temp_dir().join(format!(
        "kvlanglayout_pathlit_cli_{}.kv",
        std::process::id()
    ));
    std::fs::write(
        &file,
        "def f() -> () {\n    42 -> \"/tmp/pathlit/a\"\n}\n",
    )
    .unwrap();
    let dsn = kvlanglayout::ffi::test_dsn(&format!("pathlit_cli_{}", std::process::id()));
    let out = Command::new(bin)
        .arg(&file)
        .arg(&dsn)
        .output()
        .expect("run kvlanglayout");
    assert!(!out.status.success(), "引号路径写槽应被拒绝");
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        err.contains("string \"/tmp/pathlit/a\" is not a path; absolute paths must be unquoted"),
        "诊断文本不符：{err}"
    );
    let _ = std::fs::remove_file(&file);
    kvlanglayout::ffi::remove_test_store(&dsn);
}

#[test]
fn absolute_keys_strings_and_pointers_are_distinct() {
    let (_store, mut kv) = fresh_kv("paths");
    let source = r#"
p:*int64 = "/data/x"
q:*int64 = /data/x
text:[]char/utf32 = "/data/x"
lib setup/ {
    p:*int64 = "/data/x"
}
"#;
    compile(&mut kv, source).unwrap();
    for key in ["/lib/init/.text/@[2]int32:1,-1", "/lib/setup/init/.text/@[2]int32:1,-1"] {
        assert_eq!(kv.langtype_of(key), "*int64");
        assert_eq!(kvkind::ptr_target(&kv.get_one(key)).as_deref(), Some("/data/x"));
        assert_ne!(kvkind::body(&kv.get_one(key)), b"/data/x");
    }
    assert_eq!(kv.langtype_of("/lib/init/.text/@[2]int32:2,-1"), "rwkernel");
    assert_eq!(slot_text(&mut kv, "/lib/init/.text/@[2]int32:2,-1"), "/data/x");
    assert_eq!(kv.langtype_of("/lib/init/.text/@[2]int32:3,-1"), "[7]char/utf32");
    for literal in ["\"\"", "\"relative\"", "\"/data name\"", "\"/a//\"", "r\"/\"", "r\"/data/x\""] {
        assert!(vet(&format!("p:*int64 = {literal}\n")).is_err());
    }
}

#[test]
fn pointer_literals_keep_segment_types() {
    let (_store, mut kv) = fresh_kv("typed_path");
    let paths = [
        ("/65", "*int64"),
        ("/@int64:65", "*int64"),
        ("/@uint32:65", "*int64"),
        ("/%40int64:65", "*int64"),
        ("/@bool:true/层/@int16:-65/", "*map"),
        ("/@float32.e8m23:0x80000000", "*int64"),
    ];
    let source: String = paths.iter().enumerate()
        .map(|(index, (path, kind))| format!("p{index}:{kind} = \"{path}\"\n"))
        .collect();
    vet(&source).unwrap();
    compile(&mut kv, &source).unwrap();
    let mut stored = std::collections::HashSet::new();
    for (index, (path, kind)) in paths.iter().enumerate() {
        let key = format!("/lib/init/.text/@[2]int32:{},-1", index + 1);
        let value = kv.get_one(&key);
        assert_eq!(kv.langtype_of(&key), *kind);
        assert_eq!(kvkind::ptr_target(&value).as_deref(), Some(*path));
        assert!(stored.insert(kvkind::body(&value).to_vec()));
    }
    for path in ["/@int64:065", "/@bool:1", "/@uint8:256", "/%2F", "/@unknown:65"] {
        let source = format!("p:*int64 = \"{path}\"\n");
        assert!(vet(&source).unwrap_err().contains("KVSpace"), "{path}");
        assert!(compile(&mut kv, &source).is_err());
    }
}

#[test]
fn root_index_pointer_is_distinct_from_null_and_bare_root() {
    let (_store, mut kv) = fresh_kv("root_pointer");
    let source = r#"
root:*map = "/"
empty:*map = None
bare:*map = /
group:*map = "/a/"
text:[]char/utf32 = "/"
lib setup/ {
    root:*map = "/"
}
"#;
    compile(&mut kv, source).unwrap();
    for key in ["/lib/init/.text/@[2]int32:1,-1", "/lib/setup/init/.text/@[2]int32:1,-1"] {
        let pointer = kv.get_one(key);
        assert_eq!(kv.langtype_of(key), "*map");
        assert_eq!(kvkind::body(&pointer), &[0x80, 0]);
        assert_eq!(kvkind::ptr_target(&pointer).as_deref(), Some("/"));
    }
    let empty = kv.get_one("/lib/init/.text/@[2]int32:2,-1");
    assert_eq!(kv.langtype_of("/lib/init/.text/@[2]int32:2,-1"), "*map");
    assert_eq!(kvkind::ptr_target(&empty), None);
    assert!(kvkind::body(&empty).is_empty());
    assert_eq!(kvkind::display(&empty, "*map"), "None");
    assert_eq!(kv.langtype_of("/lib/init/.text/@[2]int32:3,-1"), "rwkernel");
    assert_eq!(slot_text(&mut kv, "/lib/init/.text/@[2]int32:3,-1"), "/");
    for invalid in [r#"p:*map = "/a""#, r#"p:*int64 = "/a/""#, r#"p:*int64 = "/""#] {
        assert!(vet(invalid).is_err(), "{invalid}");
    }
    let group = kv.get_one("/lib/init/.text/@[2]int32:4,-1");
    assert_eq!(kvkind::ptr_target(&group).as_deref(), Some("/a/"));
    assert_eq!(kv.langtype_of("/lib/init/.text/@[2]int32:5,-1"), "[1]char/utf32");
    assert_eq!(kvkind::body(&kv.get_one("/lib/init/.text/@[2]int32:5,-1")), &[b'/', 0, 0, 0]);
}

#[test]
fn global_data_access_requires_parameters() {
    let (_store, mut kv) = fresh_kv("access");
    for statement in [
        "1 -> /data/x",
        "/data/x = 1",
        "/data/x -> n:int64",
        "_println(_add(/data/x, 1))",
        "if (/data/x > 0) { _println(1) }",
        "while (/data/x > 0) { break }",
        "for (item in /data/x) { _println(item) }",
        "p:*int64 = \"/data/x\"",
        "p:*int64 = \"/@int64:65\"",
        "p:*map = \"/\"",
        "p:*map = /",
        "1 -> /data/x/{*key}",
        "\"/data/x\"/{*key} -> n:int64",
        "kvspace/_listlen(\"/data/x\") -> n:int64",
        "path:[]char/utf8 = \"/data/x\"\nkvspace/_del(path)",
        "kvspace/_listlen(\"/data/\" + \"x\") -> n:int64",
    ] {
        let source = format!("def bad(*int64 #key) -> () {{\n{statement}\n}}\n");
        let error = vet(&source).expect_err(statement);
        assert!(error.contains("rwfunc bad") && error.contains("路径"), "{source}: {error}");
        assert!(vet_with_store(&mut kv, &source).is_err());
        assert!(compile(&mut kv, &source).is_err());
        assert!(kv.get_one("/lib/bad/.text/@[2]int32:0,0").is_empty());
    }
    assert!(vet("def init() -> () {\n 1 -> /data/x\n}\n").is_err());
    assert!(vet("def bad(int64 #/data/x) -> () {}\n").is_err());
    vet("def display() -> () {\n_println(\"/data/x\")\n}\n").unwrap();
    vet("def read(*[]char/utf8 #path) -> (*int64 #count) {\nkvspace/_listlen(*path) -> *count\n}\n").unwrap();
}

#[test]
fn stack_addresses_require_local_keys() {
    let (_store, mut kv) = fresh_kv("stack_keys");
    for argument in ["", "_", "x,x", "other", "1", "\"x\"", "true", "None", "/data/x",
                     "param", "*param", "(*param)/x", "x + 1", "vthread/_vid()"] {
        let source = format!("def bad(*int64 #param) -> () {{\n1 -> x:int64\nvthread/_abskey({argument}) -> p:*int64\n}}\n");
        let error = compile(&mut kv, &source).expect_err(argument);
        assert!(error.contains("vthread/_abskey"), "{argument}: {error}");
    }
    for statement in ["&x -> p:*int64", "p:*int64 = &x", "vthread/_abskey(x) -> p:*float64",
                      "vthread/_abskey(x) -> _", "vthread/_abskey(x) -> a:*int64,b:*int64"] {
        let source = format!("def bad() -> () {{\n1 -> x:int64\n{statement}\n}}\n");
        assert!(compile(&mut kv, &source).is_err(), "{statement}");
    }
    assert!(kv.get_one("/lib/bad/.text/@[2]int32:0,0").is_empty());
    assert!(compile(&mut kv, "def vthread/abskey() -> () {}\n").is_err());
    let source = "def bitwise() -> () {\n6 & 3 -> n:int64\nvthread/_abskey(n) -> p:*int64\n}\n";
    let formatted = kvlanglayout::format(source).unwrap();
    assert!(formatted.contains("vthread/_abskey(n)"));
    compile(&mut kv, &formatted).unwrap();
    assert!(slot_text(&mut kv, "/lib/bitwise/.text/@[2]int32:1,0").starts_with("_bitand"));
    assert!(slot_text(&mut kv, "/lib/bitwise/.text/@[2]int32:2,0").starts_with("vthread/_abskey"));
    assert_eq!(slot_text(&mut kv, "/lib/bitwise/.text/@[2]int32:2,1"), "p\0*int64");
}

#[test]
fn thread_and_stack_numbers_keep_unsigned_types() {
    let (_store, mut kv) = fresh_kv("unsigned_thread");
    for name in ["vthread/_vid.c", "vthread/_stackid.c", "kvlang/_printstack.c"] {
        let path = std::path::Path::new("../rwkernel").join(name);
        let source = std::fs::read_to_string(&path).unwrap();
        kvlanglayout::code::register_rwkernel(&mut kv, &path, "clang", &source, false).unwrap();
    }
    for statement in [
        "vthread/_vid() -> id:int64", "vthread/_stackid() -> id:uint64",
        "kvlang/_printstack(\"\") -> text:[]char/utf32",
        "kvlang/_printstack(1) -> text:[]char/utf32",
        "kvlang/_printstack(uint32(1)) -> text:[]char/utf32",
        "kvlang/_printstack(uint64(18446744073709551616)) -> text:[]char/utf32",
    ] {
        let source = format!("def bad() -> () {{\n{statement}\n}}\n");
        assert!(compile(&mut kv, &source).is_err(), "{statement}");
    }
    let source = "def inspect() -> () {\nkvlang/_printstack(uint64(18446744073709551615)) -> text:[]char/utf32\n}\n";
    compile(&mut kv, source).unwrap();
    let key = "/lib/inspect/.text/@[2]int32:1,-1";
    assert_eq!(kv.langtype_of(key), "uint64");
    assert_eq!(kvkind::body(&kv.get_one(key)), &u64::MAX.to_le_bytes());
}

#[test]
fn dynamic_members_permissions_follow_the_root() {
    vet("def put(*int64 #key) -> (*'[int64]'int64 #table) {\n1 -> (*table)/{*key}\n}\n").unwrap();
    vet("def put(*int64 #key) -> (inplace *'[int64]'int64 #table) {\n(*table)/{*key} + 1 -> (*table)/{*key}\n}\n")
        .unwrap();
    for source in [
        "def bad(*int64 #key, *'[int64]'int64 #table) -> () {\n1 -> (*table)/{*key}\n}\n",
        "def bad(*int64 #key) -> (*'[int64]'int64 #table) {\n(*table)/{*key} + 1 -> (*table)/{*key}\n}\n",
        "def bad(*[]char/utf8 #path) -> () {\nkvspace/_del(*path)\n}\n",
    ] {
        let error = vet(source).unwrap_err();
        assert!(error.contains("读参") || error.contains("inplace"), "{source}: {error}");
    }
    vet("def local() -> () {\nv:int64 = 2\np:*int64 = vthread/_abskey(v)\nq:*int64 = p\n1 -> *q\n}\n").unwrap();
}

#[test]
fn expressions_compute_before_assignment_and_calls_cannot_alias() {
    let source = "def bump() -> (inplace *int64 #x) {\n*x + 1 -> *x\n}\n";
    let (_store, mut kv) = fresh_kv("separate_updates");
    compile(&mut kv, source).unwrap();
    let temporary = slot_text(&mut kv, "/lib/bump/.text/@[2]int32:1,1");
    assert_ne!(temporary.split('\0').next(), Some("*[0,1]"));
    assert_eq!(temporary, slot_text(&mut kv, "/lib/bump/.text/@[2]int32:2,-1"));
    assert_eq!(slot_text(&mut kv, "/lib/bump/.text/@[2]int32:2,1").split('\0').next(), Some("*[0,1]"));
    let caller = "def invalid() -> () {\n1 -> x:int64\n_add(x, 1) -> x\n}\n";
    assert!(vet(caller).unwrap_err().contains("both input and output"));
}

#[test]
fn write_keys_are_unique_after_forwarding() {
    let pair = "def pair(*int64 #left, *int64 #right) -> (*int64 #a, *int64 #b) {\n*left -> *a\n*right -> *b\n}\n";
    let valid = "def caller(*int64 #value) -> (*int64 #x, *int64 #y) {\npair(*value, *value) -> (*x, *y)\n}\n";
    vet(&format!("{pair}{valid}")).unwrap();
    let invalid = "def relay(*int64 #value) -> (*int64 #out) {\npair(*value, *value) -> (*out, *out)\n}\n";
    assert!(vet(&format!("{pair}{invalid}")).unwrap_err().contains("duplicate write key"));
    let (_store, mut kv) = fresh_kv("unique_writes");
    compile(&mut kv, pair).unwrap();
    assert!(vet_with_store(&mut kv, invalid).unwrap_err().contains("duplicate write key"));
    assert!(vet("def test() -> () {\n_external() -> (x:int64, x)\n}").unwrap_err().contains("duplicate write key"));
}

#[test]
fn inplace_is_required_through_calls() {
    let definition = "def increment() -> (inplace *int64 #counter) {\n*counter + 1 -> *counter\n}\n";
    let caller = "def forward() -> (*int64 #counter) {\nincrement() -> *counter\n}\n";
    let (_store, mut kv) = fresh_kv("inplace");
    assert!(vet(&format!("{definition}{caller}")).unwrap_err().contains("inplace"));
    compile(&mut kv, definition).unwrap();
    assert!(vet_with_store(&mut kv, caller).unwrap_err().contains("inplace"));
    let valid = caller.replace("(*int64", "(inplace *int64");
    compile(&mut kv, &valid).unwrap();
    compile(&mut kv, "forward() -> /data/count\n").unwrap();
}

#[test]
fn raw_quoted_path_in_write_slot_is_rejected() {
    let bin = env!("CARGO_BIN_EXE_kvlanglayout");
    let file = std::env::temp_dir().join(format!(
        "kvlanglayout_pathlit_raw_{}.kv",
        std::process::id()
    ));
    std::fs::write(
        &file,
        "def f() -> () {\n    42 -> r\"/tmp/pathlit/c\"\n}\n",
    )
    .unwrap();
    let dsn = kvlanglayout::ffi::test_dsn(&format!("pathlit_raw_{}", std::process::id()));
    let out = Command::new(bin)
        .arg(&file)
        .arg(&dsn)
        .output()
        .expect("run kvlanglayout");
    assert!(!out.status.success(), "原始串写槽应被拒绝");
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        err.contains("string \"/tmp/pathlit/c\" is not a path; absolute paths must be unquoted"),
        "原始串诊断文本不符：{err}"
    );
    let _ = std::fs::remove_file(&file);
    kvlanglayout::ffi::remove_test_store(&dsn);
}

#[test]
fn paths_follow_arguments_across_calls() {
    let (_store, mut kv) = fresh_kv("delegated");
    let leaf = "def count(*[]char/utf8 #base) -> () {\nkvspace/_listlen(*base) -> total:int64\n}\n";
    let wrapper = "def relay(*[]char/utf8 #path) -> () {\ncount(*path)\n}\n";
    let caller = "def bypass() -> () {\nrelay(\"/data/\")\n}\n";
    assert!(vet(&format!("{caller}{wrapper}{leaf}")).unwrap_err().contains("路径字面量"));
    compile(&mut kv, leaf).unwrap();
    compile(&mut kv, wrapper).unwrap();
    assert!(vet_with_store(&mut kv, caller).unwrap_err().contains("路径字面量"));
    assert!(compile(&mut kv, caller).is_err());
    compile(&mut kv, "relay(\"/data/\")\n").unwrap();
    vet("def show(*[]char/utf8 #text) -> () {\n_println(*text)\n}\ndef display() -> () {\nshow(\"/data/\")\n}\n").unwrap();
}

#[test]
fn printlib_follows_the_declared_tree() {
    let (_store, mut kv) = fresh_kv("printlib");
    let recursive = r#"
def printlib(*[]char/utf8 #root/**) -> () {
    kvspace/_listlen(*root) -> count:int64
    index:int64 = 0
    while (index < count) {
        kvspace/_listat(*root, index) -> name:[]char/utf8
        child:[]char/utf8 = *root + name
        string/_len(name) -> length:int64
        string/_char(name, length - 1) -> tail:[]char/utf8
        if (tail == "/") {
            printlib(child)
        }
        if (tail == "/") {
            xvaluehead/_getlangtype(child) -> kind:[]char/utf8
            if (kind == "rwfunc") {
                _println(child)
            } else {
                printlib(child)
            }
        }
        index = index + 1
    }
}
printlib("/lib/")
"#;
    let children = recursive.replace("#root/**", "#root/*");
    let direct = children.replace("printlib(child)", "");
    compile(&mut kv, &direct).unwrap();
    let scope = |kv: &Kv| kvkind::def_param_full(&kv.get_one("/lib/printlib/.param/@[2]int32:0,-1")).unwrap().scope as u8;
    assert_eq!(scope(&kv), 2);
    assert!(compile(&mut kv, &children).unwrap_err().contains("#root/**"));
    assert_eq!(scope(&kv), 2);
    compile(&mut kv, recursive).unwrap();
    assert_eq!(scope(&kv), 3);
    assert!(kvlanglayout::printlib(&mut kv, "/lib/printlib").contains("#root/**"));
    assert!(kvlanglayout::format(recursive).unwrap().contains("#root/**"));
    let caller = "def inspect(*[]char/utf8 #base/*) -> () {\nprintlib(*base)\n}\n";
    assert!(vet_with_store(&mut kv, caller).unwrap_err().contains("#base/**"));
    compile(&mut kv, &caller.replace("#base/*", "#base/**")).unwrap();
}

#[test]
fn child_access_requires_the_same_parent_and_preserves_read_only() {
    let lookup = r#"
def lookup(*[]char/utf8 #root/*, *[]char/utf8 #other/**) -> () {
    kvspace/_listat(*root, 0) -> name:[]char/utf8
    child:[]char/utf8 = *root + name
    kvspace/_exist(child) -> found:bool
}
"#;
    vet(lookup).unwrap();
    for invalid in [
        lookup.replace("#root/*", "#root"),
        lookup.replace("*root + name", "*root + *other"),
        lookup.replace(
            "child:[]char/utf8 = *root + name",
            "name = \"../secret/\"\n    child:[]char/utf8 = *root + name",
        ),
        lookup.replace("#root/*", "#root/***"),
        lookup.replace("*root + name", "*other + name"),
        lookup.replace("*root + name", "*root + \"../private\""),
        lookup.replace("kvspace/_exist(child) -> found:bool", "kvspace/_del(child)"),
        lookup.replace("kvspace/_exist(child) -> found:bool", "kvspace/_listat(child, 0) -> entry:[]char/utf8"),
        lookup.replace("kvspace/_exist(child) -> found:bool", "kvspace/_deltree(*root)"),
        lookup.replace("*root + name", "\"/lib/\" + name"),
    ] {
        assert!(vet(&invalid).is_err(), "{invalid}");
    }
}

#[test]
fn string_paths_do_not_gain_access_through_addresses_or_members() {
    let body = "def inspect(*[]char/utf8 #root/*) -> () {\nkvspace/_listat(*root, 0) -> name:[]char/utf8\n(*root)/{name} -> value:int64\n}\n";
    vet(body).unwrap();
    assert!(vet(&body.replace("(*root)/{name}", "root/{root}")).is_err());
    assert!(vet(&body.replace("(*root)/{name}", "root/\"../private\"")).is_err());
    assert!(vet("def bad() -> () {\ntext:[]char/utf8 = \"/data/\"\np:*[]char/utf8 = vthread/_abskey(text)\nkvspace/_listlen(*p) -> count:int64\n}\n").is_err());
    vet("def local() -> () {\np:*int64 = None\nx:int64 = 7\nvthread/_abskey(x) -> p\n_println(*p)\n}\n").unwrap();
}

#[test]
fn delegated_subtree_writes_cannot_expand_the_callers_scope() {
    let (_store, mut kv) = fresh_kv("subtree_write");
    let remove = "def remove() -> (*[]char/utf8 #root/**) {\nkvspace/_deltree(*root)\n}\n";
    let forward = "def forward() -> (*[]char/utf8 #target/*) {\nremove() -> *target\n}\n";
    assert!(vet(&remove.replace("#root/**", "#root/*")).unwrap_err().contains("#root/**"));
    assert!(vet(&format!("{forward}{remove}")).unwrap_err().contains("#target/**"));
    compile(&mut kv, remove).unwrap();
    assert!(vet_with_store(&mut kv, forward).unwrap_err().contains("#target/**"));
    compile(&mut kv, &forward.replace("#target/*", "#target/**")).unwrap();
}

#[test]
fn nested_calls_keep_the_same_path_scope_across_files() {
    let (_store, mut library) = fresh_kv("nested_scope");
    let definition = "lib p/ {\ndef count(*[]char/utf8 #root/**) -> (*int64 #result) {\nkvspace/_listlen(*root) -> *result\n}\n}\n";
    let caller = |argument: &str| format!("def visit(*[]char/utf8 #root/*) -> () {{\n_println({argument})\n}}\n");
    let shallow = caller("p/count(*root)");
    let recursive = shallow.replace("#root/*", "#root/**");
    assert!(compile(&mut library, &recursive).unwrap_err().contains("未定义函数 p/count"));
    assert!(library.get_one("/lib/visit/.src").is_empty());
    compile(&mut library, definition).unwrap();
    for target in ["*root", "\"/data/\""] {
        let mut expression = format!("p/count({target})");
        for _ in 0..4 {
            let call = caller(&expression);
            for source in [format!("{call}{definition}"), format!("{definition}{call}"), call] {
                let error = compile(&mut library, &source).unwrap_err();
                assert!(error.contains(if target == "*root" { "#root/**" } else { "路径字面量" }), "{error}");
                assert!(library.get_one("/lib/visit/.src").is_empty());
            }
            expression = format!("1 + ({expression})");
        }
    }
    compile(&mut library, &recursive).unwrap();
    compile(&mut library, &format!("{recursive}{definition}")).unwrap();
    compile(&mut library, &caller("\"/data/\"")).unwrap();
}

#[test]
fn mixed_member_access_requires_the_full_path_scope() {
    let direct = "def lookup(*[]char/utf8 #root/*, *int64 #key) -> () {\n*key -> child:int64\n(*root)/{child} -> value:int64\n}\n";
    vet(direct).unwrap();
    for path in ["(*root)/{child}/name", "(*root)/name/{child}", "(*root)/{child}/{child}"] {
        let shallow = direct.replace("(*root)/{child}", path);
        assert!(vet(&shallow).unwrap_err().contains("#root/**"), "{path}");
        vet(&shallow.replace("#root/*", "#root/**")).unwrap();
    }
}

#[test]
fn dynamic_write_forms_share_the_same_key_resolution() {
    let (_store, mut kv) = fresh_kv("dynamic_write");
    let source = "def set() -> () {\nm/:'[]char/utf8'int64 = {}\nk:[]char/utf8 = \"a\"\nm/{k} = 4\n5 -> m/{k}\nm/{k} -> v:int64\n}\n";
    let rendered = kvlanglayout::format(source).unwrap();
    assert_eq!(rendered.matches("m/{k}").count(), 3, "{rendered}");
    compile(&mut kv, &rendered).unwrap();
    let directory = "/lib/set/.text/";
    let calls = kv.list(directory, false, true).into_iter()
        .filter(|name| name.ends_with(",0") && slot_text(&mut kv, &format!("{directory}{name}")).starts_with("kvlang/_resolvekey"))
        .count();
    assert_eq!(calls, 3);
    assert!(vet(&source.replace("m/{k}", "m\u{b7}*k")).is_err());
}

#[test]
fn a_returned_map_is_a_local_group() {
    let source = r#"def inspect(*[]char/utf32 #name) -> (*int64 #rows) {
        kvlang/_function(*name) -> definition/:map
        definition/rows -> *rows
    }"#;
    vet(source).unwrap();
    assert!(vet(&source.replace("definition/rows", "/lib/rows")).is_err());
}

#[test]
fn dynamic_key_uses_the_map_inside_the_structure() {
    let (_store, mut space) = fresh_kv("nested_dynamic_key");
    let source = r#"def Nodes/ { values/:'int64'int64 = {} }
    def change(*int64 #key) -> (inplace *Nodes/ #nodes) {
        (*nodes)/values/{*key} -> old:int64
        old + 1 -> (*nodes)/values/{*key}
    }"#;
    compile(&mut space, source).unwrap();
    let directory = "/lib/change/.text/";
    let count = space.list(directory, false, true).into_iter()
        .filter(|name| name.ends_with(",0") && slot_text(&mut space, &format!("{directory}{name}")).starts_with("kvlang/_resolvekey"))
        .count();
    assert_eq!(count, 2);
    let read_only = source.replace("#key) -> (inplace *Nodes/ #nodes)", "#key, *Nodes/ #nodes) -> ()");
    assert!(vet(&read_only).unwrap_err().contains("读参 nodes 不能写入"));
}

#[test]
fn nickname_requires_explicit_access_to_the_bound_key() {
    for use_site in ["n -> *out", "n + 1 -> *out", "_copy(n) -> *out", "(*map)/{n} -> *out"] {
        let source = format!("def f(*int64 #n, *'int64'int64 #map) -> (*int64 #out) {{\n{use_site}\n}}\n");
        let error = vet(&source).unwrap_err();
        assert!(error.contains("必须写 *n"), "{error}");
    }
    vet("def f(optional *int64 #n) -> (*bool #empty) { isnullptr(n) -> *empty }").unwrap();
}

#[test]
fn typed_member_arguments_preserve_coordinates_and_limits() {
    let (_store, mut kv) = fresh_kv("member_parameters");
    let source = r#"def read(*'int64'int64 #table, *int64 #key) -> (*int64 #result) {
        (*table)/{*key} -> *result
    }
    def assign(*int64 #key, *int64 #value) -> (inplace *'int64'int64 #table) {
        *value -> (*table)/{*key}
    }
    def check(*'int64'int64 #table) -> (*int64 #x) {
        (*table)/{-9223372036854775808} -> *x
    }
    def test() -> () {
        data/:'int64'int64 = {}
        15 -> data/{-17}
        22 -> data/{-9223372036854775808}
        read(data/,-17) -> a:int64
        assign(-17,55) -> data/
        read(data/,-17) -> b:int64
        check(data/) -> c:int64
        _println(a,b,c)
    }"#;
    let rendered = kvlanglayout::format(source).unwrap();
    assert_eq!(rendered.matches("/{*key}").count(), 2, "{rendered}");
    compile(&mut kv, &rendered).unwrap();
    for (name, index) in [("read", -2), ("assign", -1)] {
        let key = format!("/lib/{name}/.text/@[2]int32:1,-2");
        assert_eq!(slot_text(&mut kv, &key), format!("*[0,{index}]\0int64"));
    }
    assert_eq!(slot_text(&mut kv, "/lib/check/.text/@[2]int32:1,-1"), "*[0,-1]/@int64:-9223372036854775808\0int64");
    for invalid in ["{*missing}", "{*1}", "{-key}"] {
        assert!(vet(&source.replace("{*key}",invalid)).is_err(), "{invalid}");
    }
    assert!(vet(&source.replace("*int64 #key", "*float64 #key")).is_err());
}

#[test]
fn fixed_array_member_is_one_typed_segment() {
    let (_store, mut kv) = fresh_kv("array_key");
    for (kind, key, encoded) in [
        ("[1]bool", "[false]", "@[1]bool:false"),
        ("[2]int32", "[-3, 9]", "@[2]int32:-3,9"),
        ("[2]float32", "[1.5,-2.25]", "@[2]float32.e8m23:0x3FC00000,0xC0100000"),
        ("[2]float64", "[-0.0,1.0]", "@[2]float64.e11m52:0x8000000000000000,0x3FF0000000000000"),
        ("[12]uint8", "[0,1,2,3,4,5,6,7,8,9,10,255]", "@[12]uint8:0,1,2,3,4,5,6,7,8,9,10,255"),
    ] {
        let source = format!("def read(*'{kind}'int64 #table) -> (*int64 #out) {{ (*table)/{key} -> *out }}");
        let rendered = kvlanglayout::format(&source).unwrap();
        compile(&mut kv, &rendered).unwrap();
        let value = slot_text(&mut kv, "/lib/read/.text/@[2]int32:1,-1");
        assert_eq!(value, format!("*[0,-1]/{encoded}\0int64"));
    }
    for key in ["[1]", "[1,2,3]", "[1,]", "[1 2,3]", "[1,\"2\"]", "[1,2.5]", "[1,2147483648]", "1"] {
        let source = format!("def read(*'[2]int32'int64 #table) -> (*int64 #out) {{ (*table)/{key} -> *out }}");
        assert!(compile(&mut kv, &source).is_err(), "{key}");
    }
    let source = "def read(*'[2]int32'int64 #table, *[2]int32 #key) -> (*int64 #out) { (*table)/{*key} -> *out }";
    compile(&mut kv, source).unwrap();
    for wrong in ["[1]int32", "[2]float32", "[2]int64", "int32"] {
        assert!(compile(&mut kv, &source.replace("*[2]int32", &format!("*{wrong}"))).is_err(), "{wrong}");
    }
}

#[test]
fn definitions_cannot_replace_packages_or_become_packages() {
    let child = "lib a/f/ {\ndef g() -> () {}\n}\n";
    let parent = "lib a/ {\ndef f() -> () {}\n}\n";
    for (first, second, path) in [(child, parent, "a/f/g"), (parent, child, "a/f")] {
        let (_store, mut kv) = fresh_kv(&path.replace('/', "_"));
        assert!(vet(&format!("{first}{second}")).unwrap_err().contains("/lib/a/f"));
        compile(&mut kv, first).unwrap();
        compile(&mut kv, first).unwrap();
        assert!(vet_with_store(&mut kv, second).unwrap_err().contains("/lib/a/f"));
        assert!(compile(&mut kv, second).is_err());
        assert!(!kv.get_one(&format!("/lib/{path}/.text/@[2]int32:0,0")).is_empty());
    }
}
