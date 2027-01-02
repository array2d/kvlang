mod support;

use kvlanglayout::{compile, init_dirs, kvkind, parser, Kv};
use support::TempDirectory;

fn library(directory: &TempDirectory) -> Kv {
    let mut library = Kv::conn(&directory.dsn());
    init_dirs(&mut library).unwrap();
    for source in [
        include_str!("../../rwkernel/xvalue/_langtype.c"),
        include_str!("../../rwkernel/xvalue/_bodylen.c"),
        include_str!("../../rwkernel/_add.c"),
        include_str!("../../rwkernel/_copy.c"),
        include_str!("../../rwkernel/ndarray/_at.c"),
        include_str!("../../rwkernel/struct/_new.c"),
    ] {
        support::declare(&mut library, source.lines().next().unwrap().strip_prefix("// ").unwrap());
    }
    support::load_print(&mut library);
    library
}

#[test]
fn numeric_siblings_keep_their_type() {
    let directory = TempDirectory::new("bit_tutorial");
    let mut store = library(&directory);
    let source = include_str!("../../tutorial/cpu/10-types/10-bit-inheritance.kv");
    compile(&mut store, source).unwrap();
    assert_eq!(store.langtype_of("/lib/Sample/encoded"), "float8/e4m3");
    assert_eq!(kvkind::body(&store.get_one("/lib/Sample/encoded")), &[56]);
    for (name, kind, pointer) in [
        ("xvalue/_bodylen", "[]bit", ""), ("xvalue/_langtype", "[]bit", ""),
        ("inspect", "[]bit", "*"), ("byte_width", "[8]bit", "*"), ("word", "[64]bit", "*"),
    ] {
        let cell = store.get_one(&format!("/lib/{name}/.param/@[2]int32:0,-1"));
        let parameter = kvkind::def_param_full(&cell).unwrap();
        assert_eq!(parameter.by_ref, pointer);
        assert_eq!(parameter.ty, kind);
    }
}

#[test]
fn read_constraint_is_not_a_value_type() {
    let directory = TempDirectory::new("bit_grammar");
    let mut store = library(&directory);
    for declaration in [
        "def f(*bit #x) -> () {}",
        "def f(*[+]bit #x) -> () {}",
        "def f(*[1,8]bit #x) -> () {}",
        "def f(*[08]bit #x) -> () {}",
        "def f(*[18446744073709551616]bit #x) -> () {}",
        "def f(**[]bit #x) -> () {}",
        "def f() -> (*[]bit #x) {}",
        "def f() -> (*[8]bit #x) {}",
        "def f() -> () { x:[]bit = 1 }",
        "def f() -> () { x:[64]bit = [1] }",
        "def f(*[]bit #x) -> () { n:int64 = *x + 1 }",
        "def f(*[]bit #x) -> () { ndarray/_at(*x, 0) -> (n:int64) }",
        "def f(*[]bit #x) -> () { *x = 1 }",
    ] {
        assert!(compile(&mut store, declaration).is_err(), "{declaration}");
        assert!(store.get_one("/lib/f/").is_empty());
    }
    for target in ["[]bit", "RW [64]bit", "int64|[]bit"] {
        let signature = format!("def _bad() -> ({target} #out)");
        assert!(parser::parse_rwkernel_declaration(&signature).is_err(), "{signature}");
    }
}

#[test]
fn bit_width_counts_encoded_bits_and_acceptance_is_directional() {
    let directory = TempDirectory::new("bit_width");
    let mut store = library(&directory);
    compile(&mut store, "def float8/e4m3 [8]bit").unwrap();
    for (index, (expected, actual, ok)) in [
        ("[]bit", "bool", true),
        ("[1]bit", "bool", false),
        ("[8]bit", "bool", true),
        ("[8]bit", "[8]bool", false),
        ("[64]bit", "[8]bool", true),
        ("[8]bit", "float8/e4m3", true),
        ("[64]bit", "int64", true),
        ("[64]bit", "float64", true),
        ("[64]bit", "[2,2]float16", true),
        ("[64]bit", "[2,2]float32", false),
        ("[64]bit", "[8]char/utf8", true),
        ("[64]bit", "[2]char/utf32", true),
        ("[64]bit", "[]int64", true),
        ("[7]bit", "[]uint8", false),
        ("[0]bit", "[0]uint8", true),
        ("[64]bit", "[]bit", false),
        ("[0]bit", "[]bit", false),
        ("[]bit", "[64]bit", true),
        ("[64]bit", "[32]bit", false),
        ("int64", "[64]bit", false),
        ("float64", "int64", false),
        ("[]bit", "map", false),
        ("[]bit", "'[int64]'int64", false),
        ("[]bit", "*int64", false),
        ("[64]bit", "[18446744073709551615,2]uint8", false),
    ].into_iter().enumerate() {
        let suffix = if actual.starts_with('\'') || actual == "map" { "/" } else { "" };
        let source = format!("def read{index}(*{expected} #v) -> () {{}}\n\
            def pass{index}(*{actual} #x) -> () {{ read{index}(*x{suffix}) -> () }}");
        let result = compile(&mut store, &source);
        assert_eq!(result.is_ok(), ok, "{source}\n{result:?}");
    }
}

#[test]
fn named_types_survive_layout_and_file_boundaries() {
    let directory = TempDirectory::new("bit_types");
    let source = "def sample float8/e4m3\ndef float8/e4m3 [8]bit\n\
        lib audio/ { def amplitude sample }\ndef float4/e2m1 [4]bit";
    let formatted = kvlanglayout::format(source).unwrap();
    assert_eq!(kvlanglayout::format(&formatted).unwrap(), formatted);
    assert!(formatted.contains("def float8/e4m3 [8]bit"));
    assert_eq!(kvlanglayout::format("def 时间/毫秒\tint64").unwrap().trim(), "def 时间/毫秒 int64");
    {
        let mut store = library(&directory);
        compile(&mut store, &formatted).unwrap();
        compile(&mut store, source).unwrap();
        assert_eq!(store.langtype_of("/lib/float8/e4m3"), kvkind::KIND_DEF_LANGTYPE);
        let wire = store.get_one("/lib/float8/e4m3");
        let definition = kvkind::def_param_full(&wire).unwrap();
        assert_eq!(definition.ty, "[8]bit");
        assert_eq!(kvkind::body(&wire), b"\0[8]bit\0");
    }
    let mut store = Kv::conn(&directory.dsn());
    compile(&mut store, "def octet(*uint8 #value) -> () {}\n def read_sample(*sample #v) -> () {}\ndef eight(*[8]bit #value) -> () {}\ndef input(*audio/amplitude #sample, *[2]float4/e2m1 #pair) -> () {\nread_sample(*sample) -> ()\n eight(*sample) -> ()\n eight(*pair) -> ()\n}").unwrap();
    let listing = kvlanglayout::printlib(&mut store, "/lib/");
    assert!(listing.contains("def audio/amplitude sample"), "{listing}");
    for invalid in [
        "def bad(*uint8 #x) -> () { input(*x, *x) -> () }",
        "def bad(*sample #x) -> () { octet(*x) -> () }",
        "def bad(*float4/e2m1 #x) -> () { octet(*x) -> () }",
        "def bad(*[8]bit #x) -> () { octet(*x) -> () }",
        "def bad(*sample #x) -> () { n:int64 = *x + 1 }",
        "def sample int64",
    ] {
        assert!(compile(&mut store, invalid).is_err(), "{invalid}");
    }
    assert_eq!(kvkind::body(&store.get_one("/lib/sample")), b"\0float8/e4m3\0");
}

#[test]
fn reject_invalid_trees_before_publication() {
    let directory = TempDirectory::new("invalid_bit_types");
    let mut store = library(&directory);
    for source in [
        "def A = uint8", "def A=uint8", "def A[8]bit", "def A [8] bit", "def A int 64",
        "def float8/e4m3 uint8",
        "def float4/e2m1 [8]bit", "def float8/e5m2 [4]bit", "def A A", "def A B\ndef B A", "def A B\ndef B C\ndef C B",
        "def A missing", "def A []bit", "def A [0]bit", "def A map", "def A struct",
        "def A uint8|int8", "def A *int64", "def A [1]uint8", "def A []char/utf8",
        "def A uint8\ndef A uint8", "def A uint8\ndef A() -> () {}",
        "def uint8 int64", "def bit int64", "def _A int64", "lib char/ { def utf8 uint8 }", "def typedpath uint8",
        "def A B\ndef B uint8\ndef use() -> () { A() -> () }",
    ] {
        assert!(compile(&mut store, source).is_err(), "{source}");
        for name in ["A", "B", "C", "uint8", "bit", "_A"] {
            assert!(store.get_one(&format!("/lib/{name}")).is_empty(), "{source}");
        }
    }
}

#[test]
fn validate_the_complete_tree_before_writing_definitions() {
    let directory = TempDirectory::new("type_order");
    let mut store = library(&directory);
    let mut source: String = (0..1024).map(|i| format!("def value{i} value{}\n", i + 1)).collect();
    assert!(compile(&mut store, &source).is_err());
    assert!(store.get_one("/lib/value0").is_empty());
    source.push_str("def value1024 bool\ndef second value512");
    compile(&mut store, &source).unwrap();
    compile(&mut store, "def one(*[8]bit #v) -> () {}\ndef pass(*value0 #x, *second #y) -> () { one(*x) -> ()\n one(*y) -> () }").unwrap();
    for conflict in ["def one int64", "def value0() -> () {}", "def second/ { x:int64 }"] {
        assert!(compile(&mut store, conflict).is_err(), "{conflict}");
    }
    compile(&mut store, "lib value0/ { def read(*value0 #v) -> () { one(*v) -> () } }").unwrap();
    let listing = kvlanglayout::printlib(&mut store, "/lib/");
    assert!(listing.contains("def value0 value1"));
    assert!(listing.contains("value0/read/"));
}

#[test]
fn typed_arrays_keep_their_element_name_and_storage() {
    let directory = TempDirectory::new("typed_array");
    let mut store = library(&directory);
    compile(&mut store, "def float8/e4m3 [8]bit\ndef Inputs/ {\n\
        pair:[2]float8/e4m3 = [1.0,2.0]\n\
        tile:[2,2]float8/e4m3 = [1.0...]\n\
        empty:[]float8/e4m3\n}").unwrap();
    for (name, kind, bytes) in [
        ("pair", "[2]float8/e4m3", &[56, 64][..]),
        ("tile", "[2,2]float8/e4m3", &[56; 4]),
        ("empty", "[]float8/e4m3", &[]),
    ] {
        let key = format!("/lib/Inputs/{name}");
        assert_eq!(store.langtype_of(&key), kind);
        assert_eq!(kvkind::body(&store.get_one(&key)), bytes);
    }
    let listing = kvlanglayout::printlib(&mut store, "/lib/");
    assert!(listing.contains("[2]float8/e4m3:[0x38,0x40]"), "{listing}");
    for invalid in ["[1.0]", "[0,56]", "[1.0,1]", "[1.0,449.0]"] {
        let source = format!("def Invalid/ {{ pair:[2]float8/e4m3 = {invalid} }}");
        assert!(compile(&mut store, &source).is_err(), "{invalid}");
        assert!(store.get_one("/lib/Invalid/").is_empty());
    }
}

#[test]
fn only_read_parameters_accept_a_descendant() {
    let directory = TempDirectory::new("inherited_reads");
    let mut store = library(&directory);
    compile(&mut store, "def duration int64\ndef milliseconds duration\ndef read_duration(*duration #input) -> () {}\ndef write_integer() -> (*int64 #result) {}\ndef update_integer() -> (*int64 #result) { *result = *result + 1 }\ndef write_duration() -> (*duration #result) {}\ndef Record/ { number:int64\n elapsed:milliseconds\n }\ndef valid(*Record/ #r) -> () { read_duration((*r)/elapsed) -> () }").unwrap();
    for statement in [
        "read_duration(r/number) -> ()",
        "write_integer() -> (r/elapsed)",
        "update_integer() -> (r/elapsed)",
        "write_duration() -> (r/number)",
        "xvalue/_bodylen(r/) -> (count:int64)",
        "xvalue/_langtype(r/) -> (name:[]char/utf8)",
    ] {
        let source = format!("def bad() -> () {{ r/:Record/ = {{}}\n {statement} }}");
        let error = compile(&mut store, &source).unwrap_err();
        assert!(error.contains("TypeError"), "{statement}: {error}");
    }
}

#[test]
fn packed_elements_require_a_count_to_prove_the_last_byte() {
    let directory = TempDirectory::new("packed_shape");
    let mut store = library(&directory);
    compile(&mut store, "def float4/e2m1 [4]bit\ndef Weights/ { value:float4/e2m1\n three:[3]float4/e2m1\n four:[4]float4/e2m1 }\ndef twelve(*[12]bit #value) -> () {}\ndef read(*Weights/ #w) -> () { twelve((*w)/three) -> () }").unwrap();
    assert_eq!(kvkind::body(&store.get_one("/lib/Weights/value")), &[0]);
    assert!(kvkind::body(&store.get_one("/lib/Weights/three")).is_empty());
    assert!(compile(&mut store, "def bad(*Weights/ #w) -> () { twelve((*w)/four) -> () }").is_err());
}

#[test]
fn type_names_do_not_select_string_operations() {
    let directory = TempDirectory::new("named_strings");
    let mut store = library(&directory);
    for name in ["charge", "time/recharge", "char/custom"] {
        let program = format!("def {name} int64\ndef add(*{name} #n) -> () {{\n    result:int64 = *n + 1\n}}");
        let error = compile(&mut store, &program).unwrap_err();
        assert!(error.contains("3:5") && error.contains("numeric operand") && error.contains(name), "{error}");
        assert!(!error.contains("concat"));
    }
}

#[test]
fn array_parameters_require_all_possible_shapes_to_fit() {
    let directory = TempDirectory::new("shape_proof");
    let mut store = library(&directory);
    compile(&mut store, "def weight [4]bit").unwrap();
    for (index, (expected, actual, accepted)) in [
        ("[+]", "[2,?]", true),
        ("[+,2]", "[3,2]", true),
        ("[+,2]", "[2,3]", false),
        ("[+,2]", "[?,2]", false),
        ("[.,.]", "[2,?]", false),
        ("[.,.]", "[3,2]", true),
        ("[0]", "[]", false),
        ("[2,*]", "[2,?]", true),
        ("[2,?]", "[2]", true),
        ("[2,?]", "[2,*,3]", false),
        ("[?,3]", "[3,3,?]", false),
        ("[]", "[+]", false),
        ("[]", "[.]", true),
    ].into_iter().enumerate() {
        let program = format!("def take{index}(*{expected}weight #x) -> () {{}}\n\
            def send{index}(*{actual}weight #x) -> () {{ take{index}(*x) -> () }}");
        let result = compile(&mut store, &program);
        assert_eq!(result.is_ok(), accepted, "{program}\n{result:?}");
    }
}

#[test]
fn array_writes_select_one_result_shape_without_narrowing_the_local() {
    let directory = TempDirectory::new("array_result");
    let mut store = library(&directory);
    for source in [
        include_str!("../../rwkernel/ndarray/_reinterpret.c"),
        include_str!("../../rwkernel/ndarray/_reshape.c"),
    ] {
        support::declare(&mut store, source.lines().next().unwrap().strip_prefix("// ").unwrap());
    }
    compile(&mut store, "def load(*[]uint8 #bytes) -> () {
        ndarray/_reinterpret(*bytes) -> (data:[+]float64)
        ndarray/_reshape(2, 2) -> (data)
    }").unwrap();
    for (row, kind) in [(1, "[]float64"), (2, "[+]float64")] {
        let cell = store.get_one(&format!("/lib/load/.text/@[2]int32:{row},1"));
        assert_eq!(kvkind::write_slot_name(&cell), ("data".into(), kind.into()));
    }
    for kind in ["[2,2]float64", "[+]float32"] {
        let source = format!("def bad(*[]uint8 #bytes) -> () {{ ndarray/_reinterpret(*bytes) -> (data:{kind}) }}");
        assert!(compile(&mut store, &source).unwrap_err().contains("cannot write"));
    }
}

#[test]
fn a_float_literal_needs_a_decimal_point_even_with_an_exponent() {
    let directory = TempDirectory::new("float_point");
    let mut store = library(&directory);
    for number in ["56e0", "-5E+1", "1e-4"] {
        let program = format!("def invalid() -> () {{ x:float64 = {number} }}");
        assert!(compile(&mut store, &program).unwrap_err().contains("小数点"));
    }
    compile(&mut store, "def Scalars/ { amount:float64 = 5.6e1\n small:float32 = -1.0E-4 }").unwrap();
    assert_eq!(kvkind::body(&store.get_one("/lib/Scalars/amount")), 56.0_f64.to_le_bytes());
}

#[test]
fn local_scalars_require_explicit_initialization_at_declaration() {
    let directory = TempDirectory::new("scalar_initializers");
    let mut store = library(&directory);
    compile(&mut store, "def float4/e2m1 [4]bit\ndef Time int64\ndef Record/ { n:Time\n value:float4/e2m1 }").unwrap();
    for kind in ["bool", "uint8", "int64", "Time", "float64", "float4/e2m1", "*int64"] {
        let source = format!("def missing() -> () {{\n    x:{kind}\n}}");
        let error = compile(&mut store, &source).unwrap_err();
        assert!(error.contains(&format!("2:5: x:{kind} 缺少初值")), "{error}");
        assert!(store.get_one("/lib/missing/").is_empty());
    }
    let error = compile(&mut store, "def delayed() -> () { x:int64\n x = 0 }").unwrap_err();
    assert!(error.contains("x:int64 缺少初值"), "{error}");
    compile(&mut store, "def defaults() -> () {
        record/:Record/
        values:[3]float4/e2m1
        scalar:float4/e2m1 = 0.0
        number:int64 = 0
        xvalue/_bodylen(scalar) -> (bytes:int64)
    }").unwrap();
    for (key, bytes) in [
        ("/lib/Record/n", 8), ("/lib/Record/value", 1),
        ("/lib/defaults/.text/@[2]int32:2,-1", 2), ("/lib/defaults/.text/@[2]int32:3,-1", 1),
    ] {
        let value = store.get_one(key);
        assert_eq!(kvkind::body(&value), vec![0; bytes], "{key}");
    }
}

#[test]
fn floating_point_literals_are_numeric_and_arrays_pack_low_bits_first() {
    let directory = TempDirectory::new("float_storage");
    let mut store = library(&directory);
    compile(&mut store, "def float4/e2m1 [4]bit
        def float8/e4m3 [8]bit
        def float8/e5m2 [8]bit
        def float16/e5m10 [16]bit
        def float16/e8m7 [16]bit
        def float32/e8m23 [32]bit
        def float64/e11m52 [64]bit
        def Weight float4/e2m1
        def Numbers/ {
            tiny:float4/e2m1 = -1.0
            pairs:[2,2]float4/e2m1 = [0.0,0.5,1.0,1.5]
            odd:[3]Weight = [1.0,-1.0,2.0]
            repeated:[3]Weight = [1.5...]
            ties:[4]Weight = [0.25,0.75,1.25,1.75]
            extrema:[4]Weight = [6.0,-6.0,0.0,-0.0]
            e4:[3]float8/e4m3 = [1.0,56.0,448.0]
            e5:[2]float8/e5m2 = [1.0,57344.0]
            half:float16/e5m10 = 1.0
            short:float16/e8m7 = 1.0
            single:float32/e8m23 = 1.0
            double:float64/e11m52 = 1.0
        }
        def literals() -> () {
            x:float4/e2m1 = -1.0
            y:[3]Weight = [1.0,-1.0,2.0]
            _copy(56.0) -> (z:float8/e4m3)
            h:float16 = 1.0
            b:bfloat16 = 1.0
        }").unwrap();
    for (key, expected) in [
        ("Numbers/tiny", &[0x0a][..]), ("Numbers/pairs", &[0x10, 0x32]),
        ("Numbers/odd", &[0xa2, 0x04]), ("Numbers/repeated", &[0x33, 0x03]),
        ("Numbers/ties", &[0x20, 0x42]), ("Numbers/extrema", &[0xf7, 0x80]),
        ("Numbers/e4", &[0x38, 0x66, 0x7e]), ("Numbers/e5", &[0x3c, 0x7b]),
        ("Numbers/half", &[0, 0x3c]), ("Numbers/short", &[0x80, 0x3f]),
        ("Numbers/single", &1.0f32.to_le_bytes()), ("Numbers/double", &1.0f64.to_le_bytes()),
        ("literals/.text/@[2]int32:1,-1", &[0x0a]), ("literals/.text/@[2]int32:2,-1", &[0xa2, 0x04]),
        ("literals/.text/@[2]int32:3,-1", &[0x66]), ("literals/.text/@[2]int32:4,-1", &[0, 0x3c]),
        ("literals/.text/@[2]int32:5,-1", &[0x80, 0x3f]),
    ] {
        assert_eq!(kvkind::body(&store.get_one(&format!("/lib/{key}"))), expected, "{key}");
    }
    for (source, target) in [("uint8 = 2", "float4/e2m1"), ("float4/e2m1 = 1.0", "uint8"),
                             ("[2]Weight = [1.0,2.0]", "uint8")] {
        let program = format!("def bad() -> () {{ x:{source}\n xvalue/_setlangtype() -> (x:{target}) }}");
        assert!(compile(&mut store, &program).unwrap_err().contains("编码位宽"), "{program}");
    }
    for invalid in [
        "float4/e2m1 = 1", "float4/e2m1 = 6.1", "float8/e4m3 = 56", "float8/e5m2 = -57345.0",
        "[3]Weight = [0.0,1,2.0]", "[3]Weight = [7.0...]", "uint8 = 1.0", "bool = 1",
    ] {
        for prefix in ["def Invalid/", "def invalid() -> ()"] {
            let source = format!("{prefix} {{ x:{invalid} }}");
            assert!(compile(&mut store, &source).is_err(), "{source}");
        }
    }
}

#[test]
fn copy_binds_one_concrete_type() {
    let directory = TempDirectory::new("same_type_copy");
    let mut store = library(&directory);
    compile(&mut store, "def float8/e4m3 [8]bit
        def float8/e5m2 [8]bit
        def Weight float8/e4m3
        def Probability float32
        def Flag bool
        def encode() -> () {
            x:float8/e4m3 = 1.0
            _copy(x) -> (y:float8/e4m3)
            z:Weight = -2.0
            probability:Probability = 0.5
            flag:Flag = true
            bytes:[2]Weight = [1.0, -2.0]
            other:[2]Weight = bytes
            vthread/_abskey(z) -> (pointer:*Weight)
            _copy(*pointer) -> (same:Weight)
            _copy(1.0) -> (z)
        }").unwrap();
    for (row, kind, body) in [
        (1, "float8/e4m3", vec![56]), (3, "Weight", vec![192]),
        (4, "Probability", 0.5f32.to_le_bytes().to_vec()), (5, "Flag", vec![1]),
        (6, "[2]Weight", vec![56, 192]),
    ] {
        let key = format!("/lib/encode/.text/@[2]int32:{row},-1");
        assert_eq!(store.langtype_of(&key), kind);
        assert_eq!(kvkind::body(&store.get_one(&key)), body);
    }
    for statement in [
        "x:Weight = -1", "x:Weight = 256", "x:Weight = 56", "x:Weight = 449.0", "x:Probability = 1",
        "x:Flag = 1", "x:Weight = true", "x:[2]Weight = [1,256]",
        "_copy(a) -> (b:uint8)", "_copy(a) -> (b:Weight)", "_copy(a) -> (b:float8/e5m2)",
        "b:uint8 = a", "b:Weight = a", "b:float8/e5m2 = a",
        "raw:uint8 = 56\n b:float8/e4m3 = raw", "raw:uint8 = 56\n _copy(raw) -> (b:float8/e4m3)",
        "_copy(1) -> (b:float64)", "_copy(a) -> (a)",
        "a:uint8 = 56", "if (true) { a:uint8 = 56 }", "_copy(56) -> (a:uint8)",
        "raw:uint8 = 56\n _copy(raw) -> (a)", "raw:uint8 = 56\n a = raw",
        "vthread/_abskey(a) -> (pointer:*float8/e4m3)\n _copy(pointer) -> (other:*float8/e4m3)",
    ] {
        let program = format!("def bad() -> () {{ a:float8/e4m3 = 1.0\n {statement} }}");
        assert!(compile(&mut store, &program).is_err(), "{statement}");
        assert!(store.get_one("/lib/bad/").is_empty());
    }
    for declaration in [
        "def _copy([]bit) -> (RW []bit)", "def _copy([]bit) -> (optional []bit)",
        "def _copy([]bit...) -> ([]bit)", "def _copy([8]bit) -> ([]bit)",
        "def _copy(uint8) -> ([]bit)", "def library/_copy([]bit) -> ([]bit)",
    ] {
        assert!(parser::parse_rwkernel_declaration(declaration).is_err(), "{declaration}");
    }
}

#[test]
fn reinterpretation_preserves_one_local_key_across_type_changes() {
    let directory = TempDirectory::new("reinterpretation");
    let mut store = library(&directory);
    compile(&mut store, "def float8/e4m3 [8]bit
        def float8/e5m2 [8]bit
        def convert() -> () {
            x:int64 = 4607182418800017408
            xvalue/_setlangtype() -> (x:float64)
            _copy(x) -> (floating:float64)
            xvalue/_setlangtype() -> (x:int64)
            _copy(x) -> (bits:int64)
            y:uint8 = 56
            xvalue/_setlangtype() -> (y:float8/e4m3)
            xvalue/_setlangtype() -> (y:float8/e5m2)
            xvalue/_setlangtype() -> (y:uint8)
            matrix:[2,2]int64 = [1,2,3,4]
            xvalue/_setlangtype() -> (matrix:[+]float64)
            vector:[]int64 = [0,0,0]
            xvalue/_setlangtype() -> (vector:[]float64)
            vthread/_abskey(vector) -> (pointer:*[3]float64)
            x‥type2:int64 = 8
            xvalue/_setlangtype() -> (x:float64)
            _copy(x‥type2) -> (independent:int64)
            flag:bool = true
            xvalue/_setlangtype() -> (flag:uint8)
            xvalue/_setlangtype() -> (flag:bool)
        }").unwrap();
    for (row, column, expected) in [
        (1, 1, "x\0int64"), (2, 0, "xvalue/_setlangtype"), (2, 1, "x\0float64"),
        (3, -1, "x\0float64"), (4, 1, "x\0int64"), (5, -1, "x\0int64"),
        (7, 1, "y\0float8/e4m3"), (8, 1, "y\0float8/e5m2"), (9, 1, "y\0uint8"),
        (11, 1, "matrix\0[2,2]float64"), (12, 1, "vector\0[3]int64"),
        (13, 1, "vector\0[3]float64"), (14, -1, "vector\0[3]float64"),
        (15, 1, "x‥type2\0int64"), (16, 1, "x\0float64"), (17, -1, "x‥type2\0int64"),
    ] {
        let wire = store.get_one(&format!("/lib/convert/.text/@[2]int32:{row},{column}"));
        assert_eq!(&kvkind::body(&wire)[5..], expected.as_bytes(), "{row},{column}");
    }
    compile(&mut store, "def branch(*bool #condition) -> () {
        n:int64 = 0
        other:float64 = 1.0
        if (*condition) {
            xvalue/_setlangtype() -> (n:float64)
            xvalue/_setlangtype() -> (other:int64)
        } else {
            xvalue/_setlangtype() -> (other:int64)
            xvalue/_setlangtype() -> (n:float64)
        }
        _copy(n) -> (result:float64)
        _copy(other) -> (bits:int64)
    }").unwrap();
    compile(&mut store, "def repeat(*bool #condition) -> () {
        n:int64 = 0
        while (*condition) {
            xvalue/_setlangtype() -> (n:float64)
            _copy(n) -> (result:float64)
            xvalue/_setlangtype() -> (n:int64)
        }
        _copy(n) -> (bits:int64)
    }").unwrap();
}

#[test]
fn reinterpretation_requires_exclusive_ownership_and_identical_storage() {
    let directory = TempDirectory::new("invalid_reinterpretation");
    let mut store = library(&directory);
    compile(&mut store, "def increment() -> (*int64 #number) { *number = *number + 1 }").unwrap();
    for statement in [
        "xvalue/_setlangtype() -> (missing:float64)",
        "increment() -> (other:int64)\n xvalue/_setlangtype() -> (other:float64)",
        "ndarray/_set(0,1) -> (other:[2]int64)\n xvalue/_setlangtype() -> (other:[2]float64)",
        "if (true) { xvalue/_setlangtype() -> (x:float64) }\n _copy(x) -> (out:int64)",
        "if (false) { y:int64 = 0 }\n xvalue/_setlangtype() -> (y:float64)",
        "xvalue/_setlangtype() -> (x:float64)\n vthread/_abskey(x) -> (p:*int64)",
        "xvalue/_setlangtype() -> (x:float64)\n y:int64 = x + 1",
        "xvalue/_setlangtype() -> (x:float64)\n x = 1",
        "xvalue/_setlangtype() -> (x:float64)\n increment() -> (x)",
        "xvalue/_setlangtype() -> (x:float64)\n vthread/_abskey(x) -> (p:*float64)\n xvalue/_setlangtype() -> (x:int64)",
        "while (true) { xvalue/_setlangtype() -> (x:float64)\n xvalue/_setlangtype() -> (x:int64)\n vthread/_abskey(x) -> (p:*int64) }",
        "xvalue/_setlangtype() -> (*source:float64)",
        "xvalue/_setlangtype() -> (*output:float64)",
        "xvalue/_setlangtype() -> (source:float64)",
        "xvalue/_setlangtype() -> (/outside:float64)",
        "xvalue/_setlangtype() -> (data/member:float64)",
        "xvalue/_setlangtype() -> (x:int32)",
        "xvalue/_setlangtype() -> (x:[1]int64)",
        "xvalue/_setlangtype() -> (x:*float64)",
        "xvalue/_setlangtype() -> (x)",
        "xvalue/_setlangtype(x) -> (x:float64)",
        "xvalue/_setlangtype() -> ()",
        "vthread/_abskey(x) -> (p:*int64)\n xvalue/_setlangtype() -> (x:float64)",
        "if (true) { vthread/_abskey(x) -> (p:*int64) }\n xvalue/_setlangtype() -> (x:float64)",
        "xvalue/_setlangtype() -> (x:float64)\n _copy(x) -> (y:int64)",
        "xvalue/_setlangtype() -> (x:float64)\n x:int64 = 1",
        "if (true) { xvalue/_setlangtype() -> (x:float64) }\n println(x) -> ()",
        "while (true) { xvalue/_setlangtype() -> (x:float64) }",
        "a:[2,2]int64 = [1,2,3,4]\n xvalue/_setlangtype() -> (a:[4]float64)",
    ] {
        let program = format!("def bad(*int64 #source) -> (*int64 #output) {{ x:int64 = 0\n {statement}\n *output = *source }}");
        assert!(compile(&mut store, &program).is_err(), "{statement}");
        assert!(store.get_one("/lib/bad/").is_empty());
    }
}
