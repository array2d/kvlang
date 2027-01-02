use kvlanglayout::{compile, init_dirs, Kv};
use rwkernellayout::SOURCE_DIGEST;

struct TempStore(String);

impl Drop for TempStore {
    fn drop(&mut self) {
        kvlanglayout::ffi::remove_test_store(&self.0);
    }
}

fn fresh_kv(tag: &str) -> (TempStore, Kv) {
    let dsn = kvlanglayout::ffi::test_dsn(&format!("registration_{tag}"));
    let store = TempStore(dsn.clone());
    kvlanglayout::ffi::remove_test_store(&dsn);

    let mut kv = Kv::conn(&dsn);
    init_dirs(&mut kv).unwrap();
    (store, kv)
}

#[test]
fn static_c_bindings_pick_the_most_specific_complete_scope() {
    use rwkernellayout::{cpu_bindings, source_digest};
    use std::path::Path;

    let implementation = |path, scope, header| {
        (
            "math/_neg.c",
            Path::new(path),
            format!("// def math/_neg(int64 #input) -> (int64 #out) on {scope}\n{header}\nvoid negate() {{}}"),
        )
    };
    let generic = implementation("base/math/_neg.c", "cpu", "");
    let arm = implementation("arm/math/_neg.c", "cpu/arm", "#include <rwkernel_slot.h>");
    let specific = implementation("native/math/_neg.c", "cpu/arm/aarch64", "#include \"kvlang_runtime.h\"");
    let mut candidates = [specific, generic, arm];
    for _ in 0..2 {
        for (architecture, target, expected) in [
            ("cpu/arm/aarch64", "host", "native/math/_neg.c"),
            ("cpu/arm/aarch64_extra", "slot", "arm/math/_neg.c"),
            ("cpu/arm64", "compute", "base/math/_neg.c"),
        ] {
            let selected = cpu_bindings(architecture, &candidates).unwrap();
            assert_eq!(selected.len(), 1);
            let binding = &selected[0];
            assert_eq!(binding.signature.name, "math/_neg");
            assert_eq!(binding.path, Path::new(expected));
            assert_eq!(binding.target, target);
            let source = &candidates.iter().find(|source| source.1 == binding.path).unwrap().2;
            assert_eq!(binding.digest, source_digest(binding.path, source).unwrap());
        }
        candidates.reverse();
    }
}

#[test]
fn static_c_bindings_validate_every_candidate_before_selection() {
    use rwkernellayout::cpu_bindings;
    use std::path::Path;

    let generic = (
        "math/_neg.c",
        Path::new("one/math/_neg.c"),
        "// def math/_neg(int64) -> (int64) on cpu\nvoid negate() {}".to_string(),
    );
    let sibling = ("math/_neg.c", Path::new("two/math/_neg.c"), generic.2.replace("on cpu", "on cpu/x86"));
    for target in ["cpu//arm", "cpu/", "cpu/C", "cpu/c"] {
        let error = cpu_bindings(target, std::slice::from_ref(&generic)).err().unwrap();
        assert!(error.contains("架构路径"), "{error}");
    }
    for (sources, expected) in [
        (vec![sibling.clone()], "no C implementation"),
        (vec![generic.clone(), (sibling.0, sibling.1, generic.2.clone())], "duplicate definition"),
        (vec![generic.clone(), ("_neg.c", sibling.1, sibling.2.clone())], "expected math/_neg.c"),
        (
            vec![generic, (sibling.0, sibling.1, sibling.2.replace("int64", "float64"))],
            "conflicting rwkernel declaration",
        ),
    ] {
        let error = cpu_bindings("cpu/arm/aarch64", &sources).err().unwrap();
        assert!(error.contains(expected), "{error}");
    }
}

#[test]
fn machine_declarations_are_checked_before_writing_the_batch() {
    use rwkernellayout::register_rwkernels;
    use std::path::Path;

    let (_store, mut library) = fresh_kv("machine-batch");
    let file = Path::new("one/_fill.c");
    let original = "// def _fill(int64 #value) -> ()\nvoid fill(long value) {}";
    for (second, expected) in [
        (original, "duplicate definition"),
        ("// def _fill(int64 #value) -> () on cpu\nvoid fill(long value) {}", "duplicate definition"),
        ("// def _fill() -> () on cpu//arm\nvoid fill() {}", "架构路径"),
        ("// def _fill() -> () on cpu/x86\nvoid fill() {}", "conflicting rwkernel declaration"),
        ("// def _fill(R int64 #value) -> () on cpu/x86\nvoid fill(long value) {}", "conflicting rwkernel declaration"),
        ("// def _fill(int64 #value) -> () on gpu\nvoid fill(long value) {}", "unsupported c"),
    ] {
        let second_file = Path::new("two/_fill.c");
        let error = register_rwkernels(
            &mut library,
            [(file, "clang", original, false), (second_file, "clang", second, false)],
        )
        .unwrap_err();
        assert!(error.contains(expected) && error.contains("two/_fill.c:1:"), "{error}");
        assert!(library.get_one("/lib/_fill").is_empty());
    }
    let c = (file, "clang", original, false);
    let rust = (Path::new("two/_fill.rs"), "rustc", "// def _fill(int64) -> () on cpu\nfn fill() {}", false);
    for order in [[c, rust], [rust, c]] {
        let error = register_rwkernels(&mut library, order).unwrap_err();
        assert!(error.contains("ambiguous implementations on cpu"), "{error}");
        assert!(library.get_one("/lib/_fill").is_empty());
    }
    register_rwkernels(&mut library, [c]).unwrap();
    let error = register_rwkernels(&mut library, [rust]).unwrap_err();
    assert!(error.contains("ambiguous implementations on cpu"), "{error}");
}

#[test]
fn cpu_dispatch_roles_are_independent_of_source_location() {
    use kvlanglayout::ffi::xh_body_slice;
    use rwkernellayout::register_rwkernel;

    let (_store, mut library) = fresh_kv("dispatch");
    for (role, header) in
        [("compute", ""), ("host", "#include \"kvlang_runtime.h\""), ("slot", "#include <rwkernel_slot.h>")]
    {
        let source = format!("// def _{role}() -> () on cpu\n{header}\nvoid {role}() {{}}");
        let base = format!("/lib/_{role}/.implementation/cpu/c");
        let register = |library: &mut Kv, directory| {
            let path = format!("{directory}/_{role}.c");
            register_rwkernel(library, path.as_ref(), "clang", &source, false).unwrap();
        };
        register(&mut library, "original");
        let time = library.get_one(&format!("{base}/‥ctime"));
        assert_eq!(xh_body_slice(&library.get_one(&format!("{base}/target"))), role.as_bytes());
        register(&mut library, "relocated");
        assert_eq!(library.get_one(&format!("{base}/‥ctime")), time);
    }
}

#[test]
fn implementations_share_a_qualified_declaration_but_change_independently() {
    use kvlanglayout::ffi::xh_body_slice;
    use rwkernellayout::register_rwkernel;

    let (_store, mut library) = fresh_kv("implementations");
    let header = "// def math/_neg(int64 #value) -> (int64 #result)";
    let rust = format!("{header} on cpu/arm\npub fn rwkernel_neg(value: u64) -> u64 {{ value.wrapping_neg() }}\n");
    let cuda = format!("{header} on gpu/nvidia\n__device__ unsigned long long rwkernel_neg(unsigned long long x) {{ return 0ULL - x; }}\n");
    let base = "/lib/math/_neg/.implementation";
    let time = format!("{base}/cpu/arm/rust/‥ctime");
    let register = |library: &mut Kv, path: &str, compiler, source| {
        register_rwkernel(library, path.as_ref(), compiler, source, false)
    };
    let c = format!(
        "{header} on cpu\n#include <stdint.h>\nuint64_t rwkernel_neg(uint64_t value) {{ return 0 - value; }}\n"
    );
    register(&mut library, "_neg.c", "clang", &c).unwrap();
    assert_eq!(xh_body_slice(&library.get_one("/lib/math/_neg/.src/cpu/c/neg.c")), c.as_bytes());
    assert!(library.get_one(&format!("{base}/cpu/c/source")).is_empty());
    let extra = "/lib/math/_neg/.src/cpu/c/old/extra.h";
    kvlanglayout::ffi::new_char_byte(&mut library, extra, b"old", "[]char/utf8").unwrap();
    let before = library.get_one(&format!("{base}/cpu/c/‥ctime"));
    register(&mut library, "_neg.c", "clang", &c).unwrap();
    assert!(library.get_one(extra).is_empty());
    assert_ne!(library.get_one(&format!("{base}/cpu/c/‥ctime")), before);
    let selector = "/lib/math/_neg/.isa";
    kvlanglayout::ffi::new_char_byte(&mut library, selector, b"cpu/arm/aarch64", "[]char/utf8").unwrap();
    register(&mut library, "_neg.rs", "rustc", &rust).unwrap();
    assert!(library.get_one(selector).is_empty());
    let original = library.get_one(&time);
    register(&mut library, "_neg.cu", "nvcc", &cuda).unwrap();
    register(&mut library, "_neg.rs", "rustc", &rust).unwrap();
    assert_eq!(library.get_one(&time), original);
    for (implementation, compiler, extension, source) in
        [("cpu/arm/rust", "rustc", "rs", &rust), ("gpu/nvidia/cuda", "nvcc", "cu", &cuda)]
    {
        let wire = library.get_one(&format!("{base}/{implementation}/compiler"));
        assert_eq!(xh_body_slice(&wire), compiler.as_bytes());
        let wire = library.get_one(&format!("/lib/math/_neg/.src/{implementation}/neg.{extension}"));
        assert_eq!(xh_body_slice(&wire), source.as_bytes());
    }
    assert!(register(&mut library, "_neg.rs", "clang", &rust).is_err());
    assert!(register(&mut library, "_other.rs", "rustc", &rust).is_err());
    let wrong = rust.replace("int64 #value", "bool #value");
    assert!(register(&mut library, "_neg.rs", "rustc", &wrong).is_err());
    let conflict = wrong.replace("cpu/arm", "cpu/x86");
    assert!(register(&mut library, "_neg.rs", "rustc", &conflict)
        .unwrap_err()
        .contains("conflicting rwkernel declaration"));
    assert_eq!(library.get_one(&time), original);
    register(&mut library, "_neg.rs", "rustc", &format!("{rust}\n")).unwrap();
    assert_ne!(library.get_one(&time), original);

    for (architecture, inactive, active, ending) in [
        ("gpu/nvidia/sm_75", ("_neg.c", "clang", &c), ("_neg.cu", "nvcc", &cuda), "\n"),
        ("cpu/x86/x86_64", ("_neg.cu", "nvcc", &cuda), ("_neg.c", "clang", &c), "\n\n"),
    ] {
        kvlanglayout::ffi::new_char_byte(&mut library, selector, architecture.as_bytes(), "[]char/utf8").unwrap();
        for (path, compiler, source) in [inactive, active] {
            let updated = format!("{source}{ending}");
            register_rwkernel(&mut library, path.as_ref(), compiler, &updated, false).unwrap();
            if path == inactive.0 {
                assert_eq!(xh_body_slice(&library.get_one(selector)), architecture.as_bytes());
            } else {
                assert!(library.get_one(selector).is_empty());
            }
        }
    }
}

#[test]
fn only_changes_to_the_most_specific_architecture_retire_the_selected_binary() {
    use kvlanglayout::ffi::{new_char_byte, xh_body_slice};

    let (_store, mut library) = fresh_kv("architecture-owner");
    let nvidia = include_str!("../../tutorial/cuda/_add.cu");
    let generic = nvidia.replace("gpu/nvidia", "gpu");
    let exact = nvidia.replace("gpu/nvidia", "gpu/nvidia/sm_90");
    let selector = "/lib/cuda/_add/.isa".to_string();
    let time = "/lib/cuda/_add/.implementation/gpu/nvidia/cuda/‥ctime";
    let source = "/lib/cuda/_add/.src/gpu/nvidia/cuda/add.cu";
    let register = |library: &mut Kv, text: &str| {
        rwkernellayout::register_rwkernel(library, "_add.cu".as_ref(), "nvcc", text, false).unwrap();
    };
    let selected = b"gpu/nvidia/sm_90";
    register(&mut library, &generic);
    new_char_byte(&mut library, &selector, selected, "[]char/utf8").unwrap();
    register(&mut library, nvidia);
    assert!(library.get_one(&selector).is_empty());
    let original = library.get_one(time);
    assert_eq!(xh_body_slice(&library.get_one(source)), nvidia.as_bytes());
    new_char_byte(&mut library, &selector, selected, "[]char/utf8").unwrap();
    for other in [nvidia, &format!("{generic}\n"), &exact.replace("sm_90", "sm_9")] {
        register(&mut library, other);
        assert_eq!(xh_body_slice(&library.get_one(&selector)), selected);
        assert_eq!(library.get_one(time), original);
    }
    register(&mut library, &format!("{nvidia}\n"));
    assert!(library.get_one(&selector).is_empty());
    assert_ne!(library.get_one(time), original);
    new_char_byte(&mut library, &selector, selected, "[]char/utf8").unwrap();
    register(&mut library, &exact);
    assert!(library.get_one(&selector).is_empty());
    assert_eq!(xh_body_slice(&library.get_one(source)), format!("{nvidia}\n").as_bytes());
}

#[test]
fn shipped_implementations_declare_each_parameter_effect() {
    let mut directories = vec![std::path::PathBuf::from("../rwkernel"), std::path::PathBuf::from("../tutorial/cuda")];
    while let Some(directory) = directories.pop() {
        for entry in std::fs::read_dir(directory).unwrap() {
            let path = entry.unwrap().path();
            if path.is_dir() {
                directories.push(path);
            } else if path.file_name().unwrap().to_str().unwrap().starts_with('_')
                && matches!(path.extension().and_then(|extension| extension.to_str()), Some("c" | "cu"))
            {
                let source = std::fs::read_to_string(&path).unwrap();
                let header = source.lines().next().unwrap().strip_prefix("// ").unwrap();
                let signature = kvlanglayout::parser::parse_rwkernel_declaration(header).unwrap().sig;
                for parameter in signature.params.iter().chain(&signature.returns) {
                    assert!(parameter.effect.is_some(), "{}: {header}", path.display());
                }
            }
        }
    }
}

#[test]
fn thread_and_stack_numbers_keep_unsigned_types() {
    let (_store, mut kv) = fresh_kv("unsigned_thread");
    for name in ["vthread/_vid.c", "vthread/_stackid.c", "kvlang/_printstack.c"] {
        let path = std::path::Path::new("../rwkernel").join(name);
        let source = std::fs::read_to_string(&path).unwrap();
        rwkernellayout::register_rwkernel(&mut kv, &path, "clang", &source, false).unwrap();
    }
    for statement in [
        "vthread/_vid() -> (id:int64)",
        "vthread/_stackid() -> (id:uint64)",
        "kvlang/_printstack(\"\") -> (text:[]char/utf32)",
        "kvlang/_printstack(1) -> (text:[]char/utf32)",
        "kvlang/_printstack(uint32(1)) -> (text:[]char/utf32)",
        "kvlang/_printstack(uint64(18446744073709551616)) -> (text:[]char/utf32)",
    ] {
        let source = format!("def bad() -> () {{\n{statement}\n}}\n");
        assert!(compile(&mut kv, &source).is_err(), "{statement}");
    }
    let source = "def inspect() -> () {\nkvlang/_printstack(uint64(18446744073709551615)) -> (text:[]char/utf32)\n}\n";
    compile(&mut kv, source).unwrap();
    let key = "/lib/inspect/.text/@[2]int32:1,-1";
    assert_eq!(kv.langtype_of(key), "uint64");
    assert_eq!(kvlanglayout::kvkind::body(&kv.get_one(key)), &u64::MAX.to_le_bytes());
}

#[test]
fn layout_is_independent_of_the_registered_architecture() {
    use kvlanglayout::ffi::new_char_byte;
    use rwkernellayout::register_rwkernel;
    use std::collections::BTreeMap;

    let source = "def sum(*int64 #a, *int64 #b) -> (*int64 #r) { cuda/_add(*a, *b) -> (*r) }";
    let host = include_str!("../../rwkernel/_bitxor.c")
        .replace("def _bitxor", "def cuda/_add")
        .replace("rwkernel_bitxor", "rwkernel_add")
        .replace("left ^ right", "left + right");
    let device = include_str!("../../tutorial/cuda/_add.cu");
    let layout = |tag, path: &str, compiler, implementation, scope: &str, architecture: &str, product: &str| {
        let (_store, mut library) = fresh_kv(tag);
        register_rwkernel(&mut library, path.as_ref(), compiler, implementation, false).unwrap();
        let name = "/lib/cuda/_add";
        let selector = format!("{name}/.isa");
        assert!(library.get_one(&selector).is_empty());
        new_char_byte(&mut library, &selector, architecture.as_bytes(), "[]char/utf8").unwrap();
        let binary = format!("{name}/{product}");
        new_char_byte(&mut library, &binary, b"published", "[]uint8").unwrap();
        let snapshot = |library: &Kv| {
            let mut values = BTreeMap::new();
            for directory in [".param/".into(), format!(".src/{scope}/"), format!(".implementation/{scope}/")] {
                let prefix = format!("{name}/{directory}");
                for child in library.list(&prefix, false, false) {
                    let key = format!("{prefix}{child}");
                    values.insert(key.clone(), library.get_one(&key));
                }
            }
            for key in [name, &selector, &binary] {
                values.insert(key.to_owned(), library.get_one(key));
            }
            values
        };
        let before = snapshot(&library);
        for text in [source, &source.replace("sum(", "sum_again("), source] {
            compile(&mut library, text).unwrap();
            assert_eq!(snapshot(&library), before);
        }
        let mut tables = BTreeMap::new();
        for table in [".param", ".text"] {
            let prefix = format!("/lib/sum/{table}/");
            let cells = library.list(&prefix, false, false);
            assert!(!cells.is_empty());
            for cell in cells {
                let key = format!("{prefix}{cell}");
                tables.insert(key.clone(), library.get_one(&key));
            }
        }
        tables
    };
    let cpu = layout("cpu_only", "_add.c", "clang", &host, "cpu/c", "cpu/x86/x86_64", "cpu/x86_64");
    let gpu =
        layout("gpu_only", "_add.cu", "nvcc", device, "gpu/nvidia/cuda", "gpu/nvidia/sm_75", "gpu/sm_75");
    assert_eq!(cpu, gpu);
}

#[test]
fn changed_header_retires_only_the_published_implementation() {
    use kvlanglayout::ffi::{attribute, new_char_byte};
    use rwkernellayout::register_rwkernel;

    let (_store, mut library) = fresh_kv("included_header");
    let source = include_str!("../../rwkernel/_add.c");
    let header = include_str!("../../rwkernel/rwkernel_argument.h");
    let directory = std::env::temp_dir().join(format!("rwkernellayout_header_{}", std::process::id()));
    std::fs::create_dir(&directory).unwrap();
    let entry = directory.join("_add.c");
    let include = directory.join("rwkernel_argument.h");
    let key = "/lib/_add/.implementation/cpu/c/target";
    let stamp = "/lib/_add/.implementation/cpu/c/‥ctime";
    let selector = "/lib/_add/.isa";
    std::fs::write(&include, header).unwrap();
    register_rwkernel(&mut library, &entry, "clang", source, false).unwrap();
    let first = library.get_one(key);
    let created = library.get_one(stamp);
    new_char_byte(&mut library, selector, b"cpu/arm/aarch64", "[]char/utf8").unwrap();
    register_rwkernel(&mut library, &entry, "clang", source, false).unwrap();
    assert!(!library.get_one(selector).is_empty());
    assert_eq!(library.get_one(stamp), created);
    let changed = format!("{header}\n");
    std::fs::write(&include, &changed).unwrap();
    register_rwkernel(&mut library, &entry, "clang", source, false).unwrap();
    std::fs::remove_file(include).unwrap();
    std::fs::remove_dir(directory).unwrap();
    assert_ne!(attribute(&first, SOURCE_DIGEST), attribute(&library.get_one(key), SOURCE_DIGEST));
    assert_ne!(library.get_one(stamp), created);
    assert!(library.get_one(selector).is_empty());
    assert_eq!(
        kvlanglayout::kvkind::body(&library.get_one("/lib/_add/.src/cpu/c/rwkernel_argument.h")),
        changed.as_bytes()
    );
}

#[test]
fn registration_and_digest_accept_only_standalone_implementations() {
    use rwkernellayout::{register_rwkernel, source_digest};
    use std::path::Path;
    let (_store, mut library) = fresh_kv("foreign_only");
    let source = include_str!("../../rwkernel/_abs.c");
    let declaration = source.lines().next().unwrap();
    for (path, body) in [
        ("_abs.kv", source),
        ("_abs.cu", source),
        ("_add.c", include_str!("../../tutorial/cuda/_add.cu")),
        ("_abs.c", declaration),
        ("_abs.c", include_str!("../../tutorial/cuda/01-add.kv")),
        ("_other.c", source),
    ] {
        let path = Path::new(path);
        assert!(source_digest(path, body).is_err());
        assert!(register_rwkernel(&mut library, path, "clang", body, false).is_err());
        assert!(library.get_one("/lib/_abs").is_empty());
    }
    let path = Path::new("_abs.c");
    assert!(register_rwkernel(&mut library, path, "nvcc", source, false).is_err());
    assert!(library.get_one("/lib/_abs").is_empty());
    register_rwkernel(&mut library, path, "clang", source, false).unwrap();
    let target = library.get_one("/lib/_abs/.implementation/cpu/c/target");
    assert_eq!(
        kvlanglayout::ffi::attribute(&target, SOURCE_DIGEST),
        Some(source_digest(path, source).unwrap().as_slice())
    );
}

#[test]
fn whole_function_and_member_kernels_are_independent() {
    use kvlanglayout::{code::publish_definition, ffi::new_char_byte, printlib};
    use rwkernellayout::register_rwkernel;

    let source = "def model/forward(*int64 #input) -> (*int64 #out) { *out = *input + 1 }";
    let cuda = include_str!("../../tutorial/cuda/_add.cu").replace("cuda/_add", "model/_forward/_add");
    let root = "/lib/model/_forward";
    let add = |store: &mut Kv| register_rwkernel(store, "_add.cu".as_ref(), "nvcc", &cuda, false).unwrap();
    let publish = |store: &mut Kv| publish_definition(store, "model/_forward", "model/forward").unwrap();
    for member_first in [true, false] {
        let (_store, mut library) = fresh_kv("compiled_and_group");
        compile(&mut library, source).unwrap();
        let wrong = publish_definition(&mut library, "model/_forward/_add", "model/forward").unwrap_err();
        assert!(wrong.contains("whole function entry must be model/_forward"), "{wrong}");
        assert!(library.get_one("/lib/model/_forward/_add").is_empty());
        if member_first {
            add(&mut library);
            publish(&mut library);
        } else {
            publish(&mut library);
            add(&mut library);
        }
        let nested = cuda.replace("_forward/_add", "_forward/cpu/_add");
        register_rwkernel(&mut library, "_add.cu".as_ref(), "nvcc", &nested, false).unwrap();
        new_char_byte(&mut library, &format!("{root}/.isa"), b"cpu/x86/x86_64", "[]char/utf8").unwrap();
        new_char_byte(&mut library, &format!("{root}/cpu/x86_64"), b"cpu", "[3]uint8").unwrap();
        new_char_byte(&mut library, &format!("{root}/_add/.isa"), b"gpu/nvidia/sm_75", "[]char/utf8").unwrap();
        new_char_byte(&mut library, &format!("{root}/_add/gpu/sm_75"), b"gpu", "[3]uint8").unwrap();
        let member = |store: &Kv| {
            [
                "/cpu/_add",
                "/cpu/_add/.src/gpu/nvidia/cuda/add.cu",
                "/cpu/_add/.param/@[2]int32:0,-2",
                "/_add",
                "/_add/.param/@[2]int32:0,-2",
                "/_add/.src/gpu/nvidia/cuda/add.cu",
                "/_add/.implementation/gpu/nvidia/cuda/‥ctime",
                "/_add/.isa",
                "/_add/gpu/sm_75",
            ]
            .map(|suffix| store.get_one(&format!("{root}{suffix}")))
        };
        let before = member(&library);
        assert!(before.iter().all(|value| !value.is_empty()));
        assert!(library.get_one(&format!("{root}/.param/@[2]int32:0,-2")).is_empty());
        let listing = printlib(&mut library, root);
        assert!(listing.contains("def model/_forward("), "{listing}");
        assert!(listing.contains("def model/_forward/_add("), "{listing}");
        assert!(listing.contains("def model/_forward/cpu/_add("), "{listing}");
        assert!(!listing.contains("cpu/x86_64") && !listing.contains("gpu/sm_75"), "{listing}");
        compile(&mut library, &source.replace("+ 1", "+ 2")).unwrap();
        for suffix in ["", "/.param/@[2]int32:0,-1", "/.isa", "/cpu/x86_64"] {
            assert!(library.get_one(&format!("{root}{suffix}")).is_empty(), "{suffix}");
        }
        assert_eq!(member(&library), before);
        publish(&mut library);
        assert_eq!(member(&library), before);
    }
}

#[test]
fn browser_bindings_belong_to_wasm_and_require_the_document_group() {
    use std::path::Path;
    let (_store, mut kv) = fresh_kv("browser");
    let directory = Path::new(env!("CARGO_MANIFEST_DIR")).join("../rwkernel");
    let mut files = std::fs::read_dir(directory.join("browser/dom")).unwrap().map(|file| file.unwrap().path()).collect::<Vec<_>>();
    files.sort();
    let sources = files.iter().map(|path| {
        let relative = path.strip_prefix(&directory).unwrap().to_str().unwrap();
        (relative, path.as_path(), std::fs::read_to_string(path).unwrap())
    }).collect::<Vec<_>>();
    assert!(rwkernellayout::cpu_bindings("cpu", &sources).unwrap().is_empty());
    rwkernellayout::register_rwkernels(&mut kv, sources.iter().map(|(_, path, text)| (*path, "clang", text.as_str(), false))).unwrap();
    for (relative, _, _) in &sources {
        let name = relative.strip_suffix(".c").unwrap();
        let target = kv.get_one(&format!("/lib/{name}/.implementation/wasm32/c/target"));
        assert_eq!(kvlanglayout::ffi::xh_body_slice(&target), b"host");
        let Some(kvlanglayout::code::StoreCallee::DefRwkernel(signature)) = kvlanglayout::code::store_callee(&kv, name) else {
            panic!("missing {name}");
        };
        let paths = signature.params.iter().chain(&signature.returns).filter_map(|p| p.fixed_path()).collect::<Vec<_>>();
        assert_eq!(paths, ["/lib/browser/document/"]);
    }
    let source = include_str!("../../tutorial/web/01-counter.kv");
    compile(&mut kv, source).unwrap();
    assert_eq!(kvlanglayout::code::checked_function(&kv, "page/mount").unwrap().architecture, "wasm32");
    assert!(compile(&mut kv, &source.replace("/lib/browser/document/", "/document/")).is_err());
    assert!(kvlanglayout::parser::check_architecture("wasm32/c").is_err());
}
