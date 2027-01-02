pub mod support;

use kvlanglayout::{compile, format, init_dirs, kvkind, printlib, vet, vet_with_store, Kv};
use std::sync::atomic::{AtomicUsize, Ordering};
use support::TempDirectory;

static SEQ: AtomicUsize = AtomicUsize::new(0);

fn fresh_kv() -> (TempDirectory, Kv) {
    let dir = TempDirectory::new(&format!("read_write_parameter_{}", SEQ.fetch_add(1, Ordering::SeqCst)));
    let mut kv = Kv::conn(&dir.dsn());
    init_dirs(&mut kv).unwrap();
    support::load_print(&mut kv);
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

fn markers(kv: &mut Kv, name: &str, columns: &[i32]) -> Vec<&'static str> {
    columns
        .iter()
        .map(|column| {
            let key = format!("/lib/{name}/.param/@[2]int32:0,{column}");
            let parameter = kvkind::def_param_full(&kv.get_one(&key)).unwrap();
            parameter.effect.map_or(if *column < 0 { "r" } else { "W" }, |effect| effect.marker())
        })
        .collect()
}

#[test]
fn variadic_reads_follow_each_original_key() {
    let (_store, mut library) = fresh_kv();
    let source = "
def relay(*int64 #first, *[]bit... #tail) -> () {
    println(*first, *tail...)
}
def pair(*int64 #number, *bool #flag, *float64 #weight) -> () {
    relay(*number, *flag, *weight)
}
def numbers(*int64... #items) -> () {
    stdio/_write(\",\", \"\", *items...)
}
def samples() -> () {
    println()
    print(\"literal...\")
    numbers()
    numbers(1,2,3)
    relay(4)
}";
    let formatted = format(source).unwrap();
    compile(&mut library, &formatted).unwrap();
    assert_eq!(markers(&mut library, "println", &[-1]), ["R"]);
    assert_eq!(markers(&mut library, "stdio/println", &[-1]), ["R"]);
    assert_eq!(markers(&mut library, "relay", &[-1, -2]), ["R", "R"]);
    assert_eq!(markers(&mut library, "pair", &[-1, -2, -3]), ["R", "R", "R"]);
    assert_eq!(library.langtype_of("/lib/relay/.text/@[2]int32:1,0"), "rwfunc");
    assert_eq!(library.langtype_of("/lib/println/.text/@[2]int32:1,0"), "rwfunc");
    assert_eq!(library.langtype_of("/lib/stdio/println/.text/@[2]int32:1,0"), "rwfunc");
    assert_eq!(library.langtype_of("/lib/stdio/2/.text/@[2]int32:1,0"), "rwkernel");
    assert!(printlib(&mut library, "/lib/relay").contains("println(*[0,-1], *[0,-2]...)"));
    assert!(printlib(&mut library, "/lib/println").contains("14(*[0,-1]...)"));
    assert!(printlib(&mut library, "/lib/14").contains("stdio/2(*[0,-1]...)"));
    assert!(printlib(&mut library, "/lib/stdio/println").contains("stdio/2(*[0,-1]...)"));
    assert!(printlib(&mut library, "/lib/stdio/2").contains("stdio/_write(\" \", \"\\n\", *[0,-1]...)"));
    assert!(library.get_one("/lib/println/.param/@[2]int32:0,-2").is_empty());
    for body in [
        "println(*tail)", "println(tail...)", "println(*first...)", "println(*tail..., *first)",
        "if (isnullptr(tail)) { println() }", "x:int64 = xvalue/_bodylen(*tail...)",
        "stdio/_write(\"\", *tail...)", "numbers(*tail...)", "numbers(1, true)",
        "println(_)", "println(None)", "group/:'int64'int64 = {}\nprintln(group/)",
        "x:int64 = 7\np:*int64 = vthread/_abskey(x)\nprintln(p)",
    ] {
        let invalid = format!("def bad(*int64 #first, *[]bit... #tail) -> () {{\n{body}\n}}");
        assert!(compile(&mut library, &invalid).is_err(), "{invalid}");
    }
}

#[test]
fn infer_all_effects_and_check_normal_exits() {
    let (_store, mut library) = fresh_kv();
    let source = "
def assign(*int64 #n) -> (*int64 #out) { *out = *n }
def choose(*bool #test, *int64 #n) -> (*int64 #out) {
    if (*test) { *out = *n }
}
def add_if(*bool #test, *int64 #n) -> (*int64 #out) {
    if (*test) { *out = *out + *n }
}
def reset_or_add(*bool #test, *int64 #n) -> (*int64 #out) {
    if (*test) { *out = 0 } else { *out = *out + *n }
}
def update_max(*int64 #candidate) -> (*int64 #maximum) {
    if (*candidate > *maximum) { *maximum = *candidate }
}
def after_write(*int64 #value) -> (*int64 #result) {
    *result = *value
    seen:int64 = *result
}
def early(*bool #stop, *int64 #n) -> (*int64 #out) {
    if (*stop) { return }
    *out = *n
}
def repeated(*int64 #n, *int64 #delta) -> (*int64 #total) {
    i:int64 = 0
    while (i < *n) {
        *total = *total + *delta
        i = i + 1
    }
}
def either(*bool #test, *int64 #n) -> (*int64 #out) {
    if (*test) { *out = *n } else { *out = 0 }
}";
    compile(&mut library, source).unwrap();
    for (function, expected) in [
        ("assign", "W"),
        ("choose", "w"),
        ("add_if", "rw"),
        ("reset_or_add", "rW"),
        ("update_max", "Rw"),
        ("after_write", "RW"),
        ("early", "w"),
        ("repeated", "rw"),
        ("either", "W"),
    ] {
        assert_eq!(markers(&mut library, function, &[-1, 1]), ["R", expected], "{function}");
    }
    for function in ["choose", "add_if", "reset_or_add", "early", "repeated", "either"] {
        assert_eq!(markers(&mut library, function, &[-2]), ["r"], "{function}");
    }
}

#[test]
fn initializing_scalar_outputs_requires_a_proof_across_calls() {
    let definitions = "
def first(*int64 #x) -> (*int64 #out) {
    *out = *x
    *out = *out + 1
}
def relay(*int64 #x) -> (*int64 #out) { first(*x) -> (*out) }
def adjust(*int64 #x) -> (*int64 #out) { *out = *out + *x }
def conditional(*bool #enabled) -> (*int64 #out) {
    if (*enabled) { *out = 1 }
}
def both(*bool #enabled) -> (*int64 #out) {
    if (*enabled) { *out = 1 } else { *out = 2 }
    *out = *out + 1
}
def mixed(*bool #enabled) -> (*int64 #out) {
    if (*enabled) { *out = 1 } else { *out = *out + 1 }
}
def optional_result() -> (optional *int64 #out) {
    if (!isnullptr(out)) { *out = 7 }
}";
    for stored in [true, false] {
        let (_store, mut library) = fresh_kv();
        if stored { compile(&mut library, definitions).unwrap(); }
        let prefix = if stored { "" } else { definitions };
        let valid = format!("{prefix}
def valid(*bool #flag) -> () {{
    relay(1) -> (n:int64)
    adjust(2) -> (n)
    n = conditional(*flag)
    both(*flag) -> (x:int64)
    y:int64 = optional_result()
    _ = optional_result()
    if (true) {{ seeded:int64 = 1 }}
    adjust(1) -> (seeded)
    println(first(n), x, y, seeded)
}}");
        compile(&mut library, &valid).unwrap();
        for name in ["first", "relay", "adjust", "both"] {
            let key = format!("/lib/{name}/.param/@[2]int32:0,1");
            let parameter = kvkind::def_param_full(&library.get_one(&key)).unwrap();
            let effect = parameter.effect.unwrap();
            assert_eq!(effect.marker(), "RW");
            assert_eq!(effect.initializes(), name != "adjust", "{name}");
            assert_eq!(parameter.ty, "int64");
        }
        for statement in [
            "adjust(2) -> (n:int64)",
            "n:int64 = conditional(*flag)",
            "mixed(*flag) -> (n:int64)",
            "if (*flag) { n:int64 = 1 }\nadjust(2) -> (n)",
            "if (false) { n:int64 = 1 }\nadjust(2) -> (n)",
            "while (*flag) { n:int64 = 1 }\nadjust(2) -> (n)",
        ] {
            let bad = format!("{prefix}\ndef bad(*bool #flag) -> () {{\n{statement}\n}}");
            let error = compile(&mut library, &bad).unwrap_err();
            assert!(error.contains("不能初始化局部标量"), "{statement}: {error}");
            assert!(library.get_one("/lib/bad/.src").is_empty());
        }
        for statement in ["println(adjust(2))", "n:int64 = 1 + conditional(*flag)"] {
            let bad = format!("{prefix}\ndef bad(*bool #flag) -> () {{\n{statement}\n}}");
            let error = compile(&mut library, &bad).unwrap_err();
            assert!(error.contains("不能独立产生值"), "{statement}: {error}");
        }
    }
}

#[test]
fn readable_optional_output_selects_the_entire_binding_even_when_omitted() {
    let (_store, mut library) = fresh_kv();
    compile(&mut library, "
def next(*int64 #n) -> (*int64 #value) { *value = *n + 1 }
def update(*int64 #n) -> (*int64 #value, optional *int64 #sum) {
    *value = next(*n)
    if (!isnullptr(sum)) { *sum = *sum + *n }
}
def notify() -> () {}
def caller() -> () {
    initial:int64 = next(6)
    update(initial) -> (result:int64, _)
    notify()
}").unwrap();
    library.del("/lib/caller/.src").unwrap();
    let dump = printlib(&mut library, "/lib/caller");
    for statement in ["initial:int64 = next(6)", "update(initial) -> (result:int64, _)", "notify()"] {
        assert!(dump.contains(statement), "{statement}: {dump}");
    }
    for (line, suggestion) in [
        ("(value:int64, _) = update(next(6))", "写参 2 可读，请写 update(next(6)) -> (value:int64, _)"),
        ("value:int64 = notify()", "没有写参，请写 notify()"),
        ("next(6)", "写参全部只写，请在 = 左侧列出全部写实参"),
        ("update(6)", "写参 2 可读，请在 -> 后用括号列出全部写实参"),
        ("update(6) -> (value:int64)", "需要 2 个写实参，实际 1 个"),
        ("next(6) -> (value:int64)", "写参全部只写，请写 value:int64 = next(6)"),
    ] {
        let error = compile(&mut library, &format!("def invalid() -> () {{ {line} }}")).unwrap_err();
        assert!(error.contains(suggestion), "{line}: {error}");
    }
}

#[test]
fn stack_instruction_names_are_reserved_before_checking_call_bindings() {
    let (_store, mut library) = fresh_kv();
    for (name, statement) in [
        ("vthread/abskey", "n:int64 = vthread/abskey()"),
        ("xvalue/setlangtype", "n:int64 = xvalue/setlangtype()"),
    ] {
        let source = format!("def {name}() -> (*int64 #value) {{ *value = 3 }}\ndef caller() -> () {{ {statement} }}");
        let error = compile(&mut library, &source).unwrap_err();
        assert!(error.contains(name) && error.contains("保留名称"), "{error}");
    }
    compile(&mut library, "
lib ndarray/ { def at() -> (*int64 #value) { *value = *value + 1 } }
def caller() -> () {
    n:int64 = 3
    ndarray/at() -> (n)
}").unwrap();
}

#[test]
fn binding_suggestions_preserve_dynamic_keys_before_lowering() {
    let (_store, mut library) = fresh_kv();
    support::load_signatures(&mut library, &["map/_new", "kvlang/_resolvekey", "_copy"]);
    compile(&mut library, "def add(*int64 #change) -> (*int64 #sum) { *sum = *sum + *change }").unwrap();
    let program = |statement: &str| format!("def caller() -> () {{
    members/:'[int64]'int64 = {{}}
    members/1 = 3
    position:int64 = 1
    total:int64 = 4
    {statement}
}}");
    for (incorrect, correct) in [
        ("members/{position} = add(2)", "add(2) -> (members/{position})"),
        ("total = add(members/{position})", "add(members/{position}) -> (total)"),
        ("vthread/_abskey(members/{position}) -> (p:*int64)", "p:*int64 = vthread/_abskey(members/{position})"),
    ] {
        let diagnostic = compile(&mut library, &program(incorrect)).unwrap_err();
        assert!(diagnostic.contains(&format!("请写 {correct}")), "{diagnostic}");
        compile(&mut library, &program(correct)).unwrap();
    }
}

#[test]
fn native_outputs_only_initialize_with_a_write_guarantee() {
    for marker in ["W", "w", "rw", "rW", "Rw", "RW"] {
        let (_store, mut library) = fresh_kv();
        support::declare(&mut library, &format!("def _update() -> ({marker} int64 #out)"));
        let binding = |name: &str| if marker.len() == 1 {
            format!("{name} = _update()")
        } else {
            format!("_update() -> ({name})")
        };
        let existing = format!("def existing() -> () {{ n:int64 = 0\n{} }}", binding("n"));
        compile(&mut library, &existing).unwrap();
        let fresh = format!("def fresh() -> () {{ {} }}", binding("n:int64"));
        let result = compile(&mut library, &fresh);
        assert_eq!(result.is_ok(), marker == "W", "{marker}: {result:?}");
        let wrong = if marker.len() == 1 { "_update() -> (n)" } else { "n = _update()" };
        let invalid = format!("def bad() -> () {{ n:int64 = 0\n{wrong} }}");
        let diagnostic = compile(&mut library, &invalid).unwrap_err();
        assert!(diagnostic.contains("写参") && diagnostic.contains("_update"), "{diagnostic}");
    }
}

#[test]
fn one_element_is_a_write_to_the_array_key() {
    let (_store, mut library) = fresh_kv();
    compile(
        &mut library,
        "
def patch(*int64 #value) -> (*[2]int64 #a) {
    (*a)[0] = *value
}
def update(*int64 #value) -> (*[2]int64 #a) {
    (*a)[0] = (*a)[1] + *value
}
def maybe_patch(*bool #enabled, *int64 #value) -> (*[2]int64 #a) {
    if (*enabled) { (*a)[0] = *value }
}",
    )
    .unwrap();
    assert_eq!(markers(&mut library, "patch", &[-1, 1]), ["R", "W"]);
    assert_eq!(markers(&mut library, "update", &[-1, 1]), ["R", "RW"]);
    assert_eq!(markers(&mut library, "maybe_patch", &[-1, -2, 1]), ["R", "r", "w"]);
}

#[test]
fn every_declared_effect_requires_its_guarantees_and_limits_access() {
    for (body, accepted) in [
        ("if (*test) { *out = 1 }", "w rw"),
        ("*out = 1", "w W rw rW"),
        ("if (*test) { *out = *out + 1 }", "rw"),
        ("if (*test) { *out = 1 } else { *out = *out + 1 }", "rw rW"),
        ("if (*out < 1) { *out = 1 }", "rw Rw"),
        ("*out = 1\nseen:int64 = *out", "rw rW Rw RW"),
    ] {
        for marker in ["r", "R", "w", "W", "rw", "rW", "Rw", "RW"] {
            let source = format!("def validate(*bool #test) -> ({marker} *int64 #out) {{ {body} }}");
            assert_eq!(passes(&source), accepted.split_whitespace().any(|allowed| allowed == marker), "{source}");
        }
    }
    for (body, required) in [("if (*test) { *out = *value }", false), ("*out = *value", true)] {
        for marker in ["r", "R"] {
            let source = format!("def validate(*bool #test, {marker} *int64 #value) -> (*int64 #out) {{ {body} }}");
            assert_eq!(passes(&source), marker == "r" || required, "{source}");
        }
    }
}

#[test]
fn declared_permissions_and_obligations_are_checked() {
    let source = "def increase(*int64 #n) -> (Rw *int64 #out) {
        if (*out < *n) { *out = *n }
    }";
    vet(source).unwrap();
    for effect in ["w", "W", "RW", "rW"] {
        let error = diagnostic(&source.replace("Rw ", &format!("{effect} ")));
        assert!(error.contains("推导为 Rw"), "{error}");
    }
    for invalid in [
        "def f(R *int64 #x) -> () {}",
        "def f() -> (W *int64 #x) {}",
        "def f(w *int64 #x) -> () {}",
        "def f() -> (r *int64 #x) {}",
        "def f() -> (RW W *int64 #x) {}",
        "def f() -> (wr *int64 #x) {}",
        "def f() -> (WR *int64 #x) {}",
        "def f(rR *int64 #x) -> () {}",
        "def f(R optional *int64 #x) -> () {}",
        "def f(r *int64 #x) -> () { *x = 3 }",
        "def f(*bool #stop, R *int64 #x) -> (*int64 #y) { if (*stop) { return }\n *y = *x }",
        "def f() -> (inplace *int64 #x) {}",
        "def f(*int64 #x) -> () { *x = 3 }",
    ] {
        assert!(!passes(invalid), "{invalid}");
    }
}

#[test]
fn logical_operators_only_read_reachable_operands() {
    let (_store, mut library) = fresh_kv();
    for name in ["_and", "_or"] {
        support::declare(&mut library, &format!("def {name}(R bool #left, R bool #right) -> (W bool #result)"));
    }
    compile(&mut library, "
def both(*bool #a, *bool #b) -> (*bool #out) { *out = *a && *b }
def either(*bool #a, *bool #b) -> (*bool #out) { *out = *a || *b }
def eager(*bool #a, *bool #b) -> (*bool #out) { *out = _and(*a,*b) }
def eager_or(*bool #a, *bool #b) -> (*bool #out) { *out = _or(*a,*b) }
def bound(optional *bool #a) -> (*bool #out) { *out = !isnullptr(a) && *a }
def skip(*bool #a) -> (*bool #out) { *out = true || *a }
def always(*bool #a) -> (*bool #out) { *out = true && *a }
def condition(*bool #a, *bool #b) -> (*int64 #out) {
    if (*a && *b) { *out = 1 }
}").unwrap();
    for name in ["both", "either", "condition"] {
        assert_eq!(markers(&mut library, name, &[-1,-2]), ["R","r"]);
    }
    for name in ["eager", "eager_or"] {
        assert_eq!(markers(&mut library, name, &[-1,-2]), ["R","R"]);
    }
    for (name, input) in [("bound", "R"), ("skip", "r"), ("always", "R")] {
        assert_eq!(markers(&mut library, name, &[-1,1]), [input,"W"]);
    }
    for expression in ["false && 42", "true || *number", "false || 0.0", "1 && true"] {
        let source = format!("def bad(*int64 #number) -> (*bool #out) {{ *out = {expression} }}");
        assert!(diagnostic(&source).contains("bool"), "{source}");
    }
    assert!(!passes("def bad(*bool #a, R *bool #b) -> (*bool #out) { *out = *a || *b }"));
}

#[test]
fn obligations_only_apply_to_bound_arguments() {
    let (_store, mut library) = fresh_kv();
    compile(
        &mut library,
        "
def save(*int64 #amount) -> (optional W *int64 #previous) {
    if (!isnullptr(previous)) { *previous = *amount }
}
def load(optional R *int64 #amount) -> (*int64 #result) {
    if (isnullptr(amount)) { return }
    *result = *amount
}
def absent(optional *int64 #amount) -> (*bool #missing) {
    *missing = isnullptr(amount)
}",
    )
    .unwrap();
    assert_eq!(markers(&mut library, "save", &[-1, 1]), ["r", "W"]);
    assert_eq!(markers(&mut library, "load", &[-1, 1]), ["R", "w"]);
    assert_eq!(markers(&mut library, "absent", &[-1, 1]), ["r", "W"]);
    assert!(!passes(
        "def incomplete(optional R *int64 #amount) -> () {
        if (isnullptr(amount)) { return }
        seen:int64 = *amount
        while (true) { seen = seen + 1 }
    }"
    ));
}

#[test]
fn kernel_effects_and_forwarding_cross_files() {
    let (_store, mut library) = fresh_kv();
    support::declare(&mut library, "def _change(int64 #delta) -> (Rw int64 #total)");
    let source = "
def relay(*int64 #d) -> (*int64 #out) { inner(*d) -> (*out) }
def inner(*int64 #d) -> (*int64 #out) { _change(*d) -> (*out) }";
    compile(&mut library, source).unwrap();
    compile(&mut library, "def outer(*int64 #d) -> (*int64 #out) { relay(*d) -> (*out) }").unwrap();
    for name in ["_change", "inner", "relay", "outer"] {
        assert_eq!(markers(&mut library, name, &[-1, 1]), ["r", "Rw"], "{name}");
    }
    let invalid = "def require(*int64 #d) -> (RW *int64 #out) { outer(*d) -> (*out) }";
    assert!(vet_with_store(&mut library, invalid).unwrap_err().contains("推导为 Rw"));
}

#[test]
fn recursive_guarantees_come_from_normal_returns() {
    let (_store, mut library) = fresh_kv();
    compile(
        &mut library,
        "
def a(*int64 #n) -> (*int64 #out) {
    if (*n > 0) { *out = b(*n - 1) } else { *out = 5 }
}
def b(*int64 #n) -> (*int64 #out) { *out = a(*n) }
def skip(*int64 #n) -> (*int64 #out) {
    if (*n > 0) { *out = skip(*n - 1) }
}",
    )
    .unwrap();
    for name in ["a", "b"] {
        assert_eq!(markers(&mut library, name, &[-1, 1]), ["R", "W"]);
    }
    assert_eq!(markers(&mut library, "skip", &[-1, 1]), ["R", "w"]);
    assert!(!passes("def recurse() -> (RW *int64 #out) { *out = recurse() }"));
}

#[test]
fn declaration_markers_follow_parameter_direction() {
    use kvlanglayout::parser::parse_rwkernel_declaration;
    for effect in ["w", "W", "rw", "rW", "Rw", "RW"] {
        let source = format!("def _update(optional R int64 #n) -> ({effect} int64 #out)");
        let declaration = parse_rwkernel_declaration(&source).unwrap();
        assert_eq!(declaration.sig.returns[0].effect.unwrap().marker(), effect);
        assert_eq!(declaration.sig.sig_string("def"), source);
        assert!(parse_rwkernel_declaration(&source.replace("optional R", effect)).is_err());
    }
    assert!(parse_rwkernel_declaration("def _update(int64 #n) -> (inplace int64 #out)").is_err());
}

#[test]
fn fixed_paths_keep_parameter_positions_across_units() {
    let (_store, mut library) = fresh_kv();
    let definition = "def kvlang/_layout(R []char/utf32 #source) -> (rw /lib/, []char/utf32 #result)";
    support::declare(&mut library, definition);
    let install = "def install(*[]char/utf32 #source) -> (/lib/, *[]char/utf32 #result) {
        kvlang/_layout(*source) -> (/lib/, *result)
    }";
    let formatted = format(install).unwrap();
    assert!(formatted.contains("(/lib/, *[]char/utf32 #result)"));
    assert_eq!(format(&formatted).unwrap(), formatted);
    compile(&mut library, &formatted).unwrap();
    let caller = "def caller() -> (/lib/) {
        install(\"def sample() -> () {}\") -> (/lib/, result:[]char/utf32)
    }";
    compile(&mut library, caller).unwrap();
    for name in ["kvlang/_layout", "install", "caller"] {
        let path = format!("/lib/{name}/.param/@[2]int32:0,1");
        let parameter = kvkind::def_param_full(&library.get_one(&path)).unwrap();
        assert_eq!(parameter.fixed_path(), Some("/lib/"));
        assert!(parameter.reads_output());
        let dump = printlib(&mut library, &format!("/lib/{name}"));
        assert!(dump.contains("rw /lib/"), "{dump}");
        assert!(!dump.contains("#/lib/"));
    }
    for column in [1, 2] {
        let cell = library.get_one(&format!("/lib/install/.text/@[2]int32:1,{column}"));
        assert!(kvkind::slot_text(kvkind::body(&cell)).starts_with(&format!("*[0,{column}]")));
    }
    for invalid in [
        caller.replace("() -> (/lib/)", "() -> ()"),
        caller.replace("/lib/", "/other/"),
        caller.replace("(/lib/, result", "(_, result"),
        caller.replace("(/lib/, result", "(\"/lib/\", result"),
        caller.replace("(/lib/, result:[]char/utf32)", "(result:[]char/utf32)"),
        caller.replace("() -> (/lib/)", "() -> (W /lib/)"),
        caller.replace("install(", "/lib/extra:int64 = 1\ninstall("),
        install.replace("/lib/", "/other/"),
    ] {
        assert!(vet_with_store(&mut library, &invalid).is_err(), "{invalid}");
    }
}

#[test]
fn fixed_value_paths_enforce_permissions_types_and_identity() {
    let (_store, mut library) = fresh_kv();
    compile(&mut library, "def increment(int64 /input) -> (int64 /output) {
        /output = /input + 1
    }").unwrap();
    let caller = "def relay(int64 /input) -> (int64 /output) { /output = increment(/input) }";
    compile(&mut library, caller).unwrap();
    vet("def distinct(int64 /data, /data/, /) -> (int64 /result) { /result = /data }").unwrap();
    for invalid in [
        caller.replace("/input", "/other"),
        caller.replace("/output", "/other"),
        caller.replace("int64 /input", "float64 /input"),
        caller.replace("increment(/input)", "increment(1)"),
        caller.replace("int64 /input", "int64 #/input"),
        caller.replace("int64 /input", "int64 /input/"),
        caller.replace("int64 /input", "*int64 /input"),
        caller.replace("int64 /input", "optional int64 /input"),
        caller.replace("int64 /input", "/input"),
        caller.replace("/output", "/input"),
        "def bad(int64 /input) -> () { /input = 1 }".to_owned(),
        "def bad() -> (W int64 /output) { x:int64 = /output }".to_owned(),
    ] {
        assert!(vet_with_store(&mut library, &invalid).is_err(), "{invalid}");
    }
}

#[test]
fn compile_persists_read_write_in_kvspace_and_printlib_reconstructs_it() {
    let (_store, mut kv) = fresh_kv();
    support::declare(&mut kv, NATIVE_ACC);
    let src = concat!(
        "def add_to(*int64 #d) -> (*int64 #acc) {\n",
        "    *acc = *acc + *d\n",
        "}\n",
    );
    compile(&mut kv, src).unwrap();

    for base in ["/lib/add_to", "/lib/_native_acc"] {
        for column in [-1, 1] {
            let wire = kv.get_one(&format!("{base}/.param/@[2]int32:0,{column}"));
            let parameter = kvkind::def_param_full(&wire).unwrap();
            assert_eq!(parameter.value_type(), "int64");
            assert_eq!(parameter.reads_output(), column > 0);
            assert!(!parameter.optional);
            assert!(kv.get_one(&format!("{base}/[0,{column}]")).is_empty());
        }
    }
    let src_copy = kvkind::value_string(&kv.get_one("/lib/add_to/.src"));
    assert!(
        src_copy == src.trim_end(),
        ".src must preserve the original declaration, got={src_copy:?}"
    );
    let dumped = printlib(&mut kv, "/lib/add_to");
    assert!(
        dumped.contains("RW *int64 #acc)"),
        "printlib must restore effects from .param/[0,1], got={dumped:?}"
    );
    assert!(dumped.contains(".param/[0,1] def langtype:RW *int64 #acc"), "{dumped}");
    assert!(dumped.contains(".text/[0,0] rwfunc"), "{dumped}");
    let full_dump = printlib(&mut kv, "/lib");
    assert!(
        !full_dump.contains("def native_acc()"),
        "printlib(/lib) printed a def rwkernel as an empty rwfunc, got={full_dump:?}"
    );
    assert!(
        full_dump.contains("/lib/_native_acc/.param/[0,1] def langtype:RW int64 #acc"),
        "printlib(/lib) must list the def rwkernel write slot, got={full_dump:?}"
    );

    assert_eq!(record(&mut kv, "/lib/add_to"), "ALWAYS_RESUMABLE");
}

#[test]
fn read_write_supports_member_writes_and_delegation_and_crash_resume_propagation() {
    let member_src = "\
def Counter/ {
    x:int64=0
}
def bump(*int64 #d) -> (*/lib/Counter/ #p) {
    (*p)/x = (*p)/x + *d
}
";
    assert!(
        passes(member_src),
        "member read+write in one instruction must pass; diag={:?}",
        diagnostic(member_src)
    );

    let (_store, mut kv) = fresh_kv();
    support::declare(&mut kv, NATIVE_ACC);
    let delegate_src = concat!(
        "def wrap_acc(*int64 #d) -> (*int64 #acc) {\n",
        "    _native_acc(*d) -> (*acc)\n",
        "}\n",
        "def local_caller() -> () {\n",
        "    v:int64 = 10\n",
        "    wrap_acc(5) -> (v)\n",
        "}\n",
        "lib global_caller/ {\n",
        "    /tmp/read_write_global_target = 10\n",
        "    wrap_acc(5) -> (/tmp/read_write_global_target)\n",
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
    support::declare(&mut kv, NATIVE_ACC);
    compile(&mut kv, src).unwrap();
    names
        .iter()
        .map(|n| record(&mut kv, &format!("/lib/{n}")))
        .collect()
}

const NATIVE_ACC: &str = "def _native_acc(int64 #d) -> (RW int64 #acc)";

#[test]
fn crash_resume_separates_self_increment_from_writeback() {
    let src = "def inc() -> () {\n\tx:int64 = 1\n\tx = x + 1\n\tprintln(x)\n}\n";
    assert_eq!(verdicts(src, &["inc"]), ["ALWAYS_RESUMABLE"]);
}

#[test]
fn crash_resume_loop_increment_uses_independent_slots() {
    let src = "def lp() -> () {\n\ti:int64 = 0\n\twhile (i < 10) {\n\t\ti = i + 1\n\t}\n}\n";
    assert_eq!(verdicts(src, &["lp"]), ["ALWAYS_RESUMABLE"]);
}

#[test]
fn crash_resume_read_write_expressions_write_from_temporaries() {
    let src = concat!(
        "def window(*int64 #b0) -> (*int64 #c, *int64 #x) {\n",
        "\tb:int64 = *b0 + 0\n\t*c = *c + 1\n\t*x = *x + b\n}\n",
    );
    assert_eq!(verdicts(src, &["window"]), ["ALWAYS_RESUMABLE"]);
}

#[test]
fn crash_resume_distinguishes_scalar_expressions_from_read_write_calls() {
    let src = concat!(
        "def add_to(*int64 #d) -> (*int64 #acc) {\n\t*acc = *acc + *d\n}\n",
        "def set0() -> (*[]int64 #acc) {\n\t(*acc)[0] = 9\n}\n",
        "def outer() -> (*[]int64 #x) {\n\t*x = set0()\n}\n",
        "def wrap_acc(*int64 #d) -> (*int64 #acc) {\n\t_native_acc(*d) -> (*acc)\n}\n",
    );
    assert_eq!(
        verdicts(src, &["add_to", "set0", "outer", "wrap_acc"]),
        [
            "ALWAYS_RESUMABLE",
            "CONDITIONALLY_RESUMABLE:0<-caller",
            "CONDITIONALLY_RESUMABLE:0<-caller",
            "NOT_RESUMABLE:0:unverified:_native_acc"
        ]
    );
}

#[test]
fn crash_resume_callers_of_a_reading_callee() {
    let src = concat!(
        "def add_to(*int64 #d) -> (*int64 #acc) {\n\t*acc = *acc + *d\n}\n",
        "def local_caller() -> () {\n\tv:int64 = 10\n\tadd_to(5) -> (v)\n}\n",
        "lib global_caller/ {\n\t/tmp/g = 10\n\tadd_to(5) -> (/tmp/g)\n}\n",
    );
    assert_eq!(
        verdicts(src, &["local_caller", "global_caller/init"]),
        ["CONDITIONALLY_RESUMABLE:1<-0", "NOT_RESUMABLE:1:/tmp/g"]
    );
}

#[test]
fn crash_resume_plain_unresolved_and_read_write_read() {
    let src = concat!(
        "def plain(*int64 #a) -> (*int64 #r) {\n\tb:int64 = *a + 1\n\t*r = b\n}\n",
        "def unres() -> () {\n\tv:int64 = 0\n\text/_f(1)\n}\n",
        "def bump() -> (*int64 #acc) {\n\t*acc = *acc + 1\n}\n",
        "def user() -> () {\n\tv:int64 = 3\n\tbump() -> (v)\n\tprintln(v)\n}\n",
    );
    assert_eq!(
        verdicts(src, &["plain", "unres", "user"]),
        [
            "ALWAYS_RESUMABLE",
            "NOT_RESUMABLE:1:unverified:ext/_f",
            "CONDITIONALLY_RESUMABLE:1<-0"
        ]
    );
}

#[test]
fn crash_resume_read_then_overwrite_and_join() {
    let src = concat!(
        "def rto(*int64 #c) -> () {\n\ta:int64 = 1\n\tif (*c > 0) {\n",
        "\t\tt:int64 = a\n\t\ta = t + 1\n\t\ta = a + t\n\t\tprintln(a)\n\t}\n}\n",
        "def join(*int64 #c) -> () {\n\tx:int64 = 0\n\tif (*c > 0) {\n\t\tx = 5\n",
        "\t} else {\n\t\tx = 7\n\t}\n\tx = x + 1\n\tprintln(x)\n}\n",
    );
    assert_eq!(
        verdicts(src, &["rto", "join"]),
        [
            "ALWAYS_RESUMABLE",
            "ALWAYS_RESUMABLE"
        ]
    );
}

#[test]
fn crash_resume_anchor_regressions() {
    let src = concat!(
        "def g1() -> () {\n\ts:int64 = 1\n\tt:int64 = s\n\ts = 100\n\t_native_acc(t) -> (s)\n}\n",
        "lib g2b/ {\n\ts:int64 = 0\n\tu:int64 = /tmp/g\n\tv:int64 = u\n\t/tmp/g = 7\n\t_native_acc(v) -> (s)\n}\n",
        "def g4() -> () {\n\ti:int64 = 0\n\ts:int64 = 0\n\twhile (i < 3) {\n\t\t_native_acc(i) -> (s)\n\t\ti = i + 1\n\t}\n}\n",
        "def g5() -> () {\n\ti:int64 = 0\n\ta:[]int64 = [1, 2, 3]\n\twhile (i < 3) {\n\t\ta[0] = a[0] + i\n\t\ti = i + 1\n\t}\n}\n",
    );
    assert_eq!(
        verdicts(src, &["g1", "g2b/init", "g4", "g5"]),
        [
            "NOT_RESUMABLE:3:unverified:_native_acc",
            "NOT_RESUMABLE:4:unverified:_native_acc",
            "NOT_RESUMABLE:5:unverified:_native_acc",
            "CONDITIONALLY_RESUMABLE:7<-entry"
        ]
    );
}

#[test]
fn store_resident_callees_are_resolved() {
    let (_store, mut kv) = fresh_kv();
    support::declare(&mut kv, "def mp/_native_acc(int64 #d) -> (RW int64 #acc)");
    compile(
        &mut kv,
        "lib mp/ {\n\tdef add_to(*int64 #d) -> (*int64 #acc) {\n\t\t*acc = *acc + *d\n\t}\n}\n",
    )
    .unwrap();
    let h = "lib other/ {\n\tdef h(*int64 #d) -> (RW *int64 #acc) {\n\t\tmp/_native_acc(*d) -> (*acc)\n\t}\n}\n";
    assert!(!passes(h), "without the store the callee mark is unknown");
    vet_with_store(&mut kv, h).unwrap();
    compile(
        &mut kv,
        concat!(
            "lib other/ {\n",
            "\tdef g() -> () {\n\t\tv:int64 = 1\n\t\tmp/_native_acc(5) -> (v)\n\t}\n",
            "\tdef h(*int64 #d) -> (*int64 #acc) {\n\t\tmp/_native_acc(*d) -> (*acc)\n\t}\n",
            "\tdef k(*int64 #d) -> (*int64 #x) {\n\t\tmp/add_to(*d) -> (*x)\n\t}\n",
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
fn required_reads_ignore_literals_member_keys_and_shadowing() {
    for src in [
        "def f() -> (RW *char/utf8 #acc) {\n\t*acc = \"acc\"\n}\n",
        "def f(*int64 #d) -> (RW *int64 #acc) {\n\t*acc = println(\"acc\")\n}\n",
        "def S/ {\n\tacc:int64=0\n}\ndef f(*/lib/S/ #q) -> (RW *int64 #acc) {\n\t*acc = (*q)/acc\n}\n",
    ] {
        assert!(diagnostic(src).contains("推导为 W"), "must be rejected as never read: {src}");
    }
    let shadow = "def f(*[]int64 #d) -> (*int64 #acc) {\n\t*acc = 0\n\tfor (acc in *d) {\n\t\t*acc = acc + 1\n\t}\n}\n";
    assert!(
        diagnostic(shadow).contains("shadows a parameter"),
        "{}",
        diagnostic(shadow)
    );
    let write_shadow =
        "def f(*[]int64 #d) -> (*int64 #r) {\n\tfor (r in *d) {\n\t\tprint(r)\n\t}\n}\n";
    assert!(
        diagnostic(write_shadow).contains("shadows a parameter"),
        "{}",
        diagnostic(write_shadow)
    );
    assert!(!passes(
        "def f(*[]int64 #d) -> () {\n\tfor (d in *d) {\n\t\tprint(d)\n\t}\n}\n"
    ));
}

#[test]
fn read_write_dynamic_member_write_counts() {
    let src = "def put(*int64 #k, *int64 #v) -> (*'[int64]'int64 #m) {\n\t(*m)/{*k} = (*m)/{*k} + *v\n}\n";
    assert!(
        passes(src),
        "dynamic member RMW must pass: {}",
        diagnostic(src)
    );
}

#[test]
fn vet_and_compile_read_the_same_rwkernel_declaration() {
    let src = "def w(*int64 #d) -> (*int64 #acc) {\n\t*acc = _native_acc(*d)\n}\n";
    let (_store, mut kv) = fresh_kv();
    support::declare(&mut kv, "def _native_acc(int64 #d) -> (int64 #acc)");
    vet_with_store(&mut kv, src).unwrap();
    compile(&mut kv, src).unwrap();
}

#[test]
fn read_write_dynamic_member_write_survives_format() {
    let src = "def put(*int64 #k, *int64 #v) -> (*'[int64]'int64 #m) {\n\t(*m)/{*k} = (*m)/{*k} + *v\n}\n";
    let formatted = format(src).unwrap();
    assert!(
        passes(&formatted),
        "{formatted}\n{}",
        diagnostic(&formatted)
    );
}

#[test]
fn duplicate_definitions_cannot_replace_read_write_permissions() {
    let rwfunc = concat!(
        "def g(*int64 #d) -> (*int64 #acc) {\n\t*acc = *acc + *d\n}\n",
        "def g(*int64 #d) -> (*int64 #acc) {\n\t*acc = *d\n}\n",
        "def f(*int64 #d) -> (*int64 #r) {\n\t*r = g(*d)\n}\n",
    );
    assert!(
        diagnostic(rwfunc).contains("duplicate definition"),
        "{}",
        diagnostic(rwfunc)
    );
    let (_store, mut kv) = fresh_kv();
    support::declare(&mut kv, NATIVE_ACC);
    let different = kvlanglayout::parser::parse_rwkernel_declaration(
        "def _native_acc(int64 #d) -> (int64 #acc)",
    ).unwrap();
    let error = kvlanglayout::code::declare_rwkernel(&mut kv, &different.sig, true).unwrap_err();
    assert!(error.contains("conflicting rwkernel declaration"), "{error}");
    support::declare(&mut kv, NATIVE_ACC);
}

#[test]
fn declared_kernel_read_write_mark_applies_to_add() {
    let (_store, mut kv) = fresh_kv();
    support::declare(&mut kv, "def _add(int64 #a, int64 #b) -> (RW int64 #acc)");
    let src = "def f(*int64 #x) -> (*int64 #r) {\n\t_add(*x, 1) -> (*r)\n}\n";
    vet_with_store(&mut kv, src).unwrap();
}
