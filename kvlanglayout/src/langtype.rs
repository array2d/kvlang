fn known_kind(k: &str) -> bool {
    matches!(
        k,
        "bool"
            | "int8"
            | "int16"
            | "int32"
            | "int64"
            | "uint8"
            | "uint16"
            | "uint32"
            | "uint64"
            | "float32"
            | "float64"
            | "float16"
            | "bfloat16"
            | "char/utf32"
            | "char/utf8"
            | "char/ascii"
            | "map"
            | "ptr"
            | "rwkernel"
            | "rwfunc"
            | "scope"
            | "struct"
            | "time"
    )
}

pub(crate) fn valid_structref(s: &str) -> bool {
    let Some(rest) = s.strip_prefix("/lib/").and_then(|path| path.strip_suffix('/')) else {
        return false;
    };
    !rest.is_empty()
        && !super::symbol::rwkernel_instruction_has_prefix(rest)
        && rest.split('/').all(|seg| {
            !matches!(seg, "" | "." | "..")
                && !super::scanner::has_token_delim(seg)
                && seg.bytes().all(|b| b != b'"' && b != b'\'')
        })
}

fn valid_base(s: &str) -> bool {
    if s.is_empty() {
        return false;
    }
    known_kind(s)
}

pub(crate) fn named_element(target: &str) -> Option<&str> {
    let name = match target.strip_prefix('[') {
        Some(array) => {
            let (dimensions, element) = array.split_once(']')?;
            if !valid_dims(dimensions) { return None; }
            element
        }
        None => target,
    };
    (!known_kind(name) && !matches!(name, "bit" | "any" | "typedpath") && name.split('/').all(|part| {
        part.starts_with(char::is_alphabetic)
            && part.chars().all(|character| character == '_' || character.is_alphanumeric())
    })).then_some(name)
}

fn elem_is_variable(s: &str) -> bool {
    s == "?" || s == "*" || s == "+"
}

fn valid_elem(s: &str) -> bool {
    if s.is_empty() {
        return false;
    }
    matches!(s, "." | "?" | "*" | "+") || s.bytes().all(|b| b.is_ascii_digit())
}

fn valid_dims(s: &str) -> bool {
    if s.is_empty() {
        return true;
    }
    let mut nvar = 0;
    for e in s.split(',') {
        if !valid_elem(e) {
            return false;
        }
        if elem_is_variable(e) {
            nvar += 1;
            if nvar > 1 {
                return false;
            }
        }
    }
    true
}

fn valid_shape(s: &str) -> bool {
    if s.is_empty() {
        return false;
    }
    if let Some(rest) = s.strip_prefix('[') {
        let end = match rest.find(']') {
            Some(e) => e,
            None => return false,
        };
        if !valid_dims(&rest[..end]) {
            return false;
        }
        let base = &rest[end + 1..];
        return !base.is_empty() && valid_base(base);
    }
    valid_base(s)
}

pub(crate) fn valid_scalar(s: &str) -> bool {
    matches!(
        s,
        "bool"
            | "int8"
            | "int16"
            | "int32"
            | "int64"
            | "uint8"
            | "uint16"
            | "uint32"
            | "uint64"
            | "float32"
            | "float64"
    )
}

pub(crate) fn array_key(kind: &str) -> Option<&str> {
    let (length, element) = kind.strip_prefix('[')?.split_once(']')?;
    let count = length.parse::<usize>().ok()?;
    ((1..=12).contains(&count) && !length.starts_with(['+', '0']) && valid_scalar(element))
        .then_some(element)
}

fn valid_key(key: &str) -> bool {
    let mut segments = key.split('/');
    while let Some(segment) = segments.next() {
        let valid = match segment {
            "[]char" => matches!(segments.next(), Some("utf8" | "utf32" | "ascii")),
            "[int64]" => true,
            scalar => valid_scalar(scalar) || array_key(scalar).is_some(),
        };
        if !valid {
            return false;
        }
    }
    true
}

fn valid_atom(s: &str) -> bool {
    if let Some(rest) = s.strip_prefix('*').or_else(|| s.strip_prefix('@')) {
        return rest.is_empty() || valid_atom(rest);
    }
    if s.starts_with('/') {
        return valid_structref(s);
    }
    if let Some(mapping) = s.strip_prefix('\'') {
        return mapping.split_once('\'').is_some_and(|(key, value)| {
            valid_key(key) && !value.is_empty() && valid_langtype(value)
        });
    }
    valid_shape(s)
}

pub fn valid_langtype(expr: &str) -> bool {
    if let Some(inner) = expr.strip_prefix('(').and_then(|r| r.strip_suffix(')')) {
        return valid_langtype(inner);
    }
    expr.is_empty() || expr.split('|').all(valid_atom)
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum BitWidth {
    Any,
    Fixed(u64),
}

pub(crate) fn bit_width(target: &str) -> Option<BitWidth> {
    let digits = target.strip_prefix('[')?.strip_suffix("]bit")?;
    if digits.is_empty() {
        return Some(BitWidth::Any);
    }
    if !digits.bytes().all(|digit| digit.is_ascii_digit()) || digits.len() > 1 && digits.starts_with('0') {
        return None;
    }
    digits.parse().ok().map(BitWidth::Fixed)
}

pub(crate) fn scalar_bits(kind: &str) -> Option<u64> {
    Some(match kind {
        "bool" => 1,
        "char/utf8" | "char/ascii" => 8,
        "float16" | "bfloat16" => 16,
        "float32" | "char/utf32" => 32,
        "float64" | "time" => 64,
        _ => match super::builtin::int_kind_width(kind) {
            0 => return None,
            width => width as u64,
        },
    })
}

pub(crate) enum ReadConstraint {
    Proven,
    BodyLength(u64),
    ConcreteShape,
}

pub(crate) fn representation(
    element: &str,
    mut parent: impl FnMut(&str) -> Option<String>,
    mut visit: impl FnMut(&str),
) -> Result<u64, String> {
    let mut current = std::borrow::Cow::Borrowed(element);
    let mut visited = std::collections::HashSet::new();
    loop {
        if let Some(bits) = scalar_bits(&current) {
            return Ok(bits);
        }
        if let Some(BitWidth::Fixed(width @ 1..)) = bit_width(&current) {
            return Ok(width);
        }
        if !visited.insert(current.to_string()) {
            return Err(format!("循环继承 {current}"));
        }
        if named_element(&current) != Some(&current) {
            return Err(format!("无效的单值父类型 {current:?}"));
        }
        let next = parent(&current).ok_or_else(|| format!("未知父类型 {current}"))?;
        visit(&next);
        current = std::borrow::Cow::Owned(next);
    }
}

struct Representation {
    array: bool,
    dynamic: bool,
    boolean: bool,
    width: u64,
    bits: u64,
}

fn value_representation(
    actual: &str, parent: impl FnMut(&str) -> Option<String>, mut visit: impl FnMut(&str),
) -> Option<Representation> {
    let (shape, element) = match actual.strip_prefix('[').and_then(|text| text.split_once(']')) {
        Some((shape, element)) => (Some(shape), element),
        None => (None, actual),
    };
    let mut boolean = element == "bool";
    let width = representation(element, parent, |name| {
        visit(name);
        boolean |= name == "bool";
    }).ok()?;
    let mut bits = width;
    let mut dynamic = false;
    for dimension in shape.into_iter().flat_map(|text| text.split(',')) {
        if matches!(dimension, "" | "." | "+" | "?" | "*") {
            dynamic = true;
        } else {
            bits = bits.checked_mul(dimension.parse().ok()?)?;
        }
    }
    Some(Representation { array: shape.is_some(), dynamic: dynamic && bits != 0, boolean, width, bits })
}

pub(crate) fn storage_bytes(actual: &str, parent: impl FnMut(&str) -> Option<String>) -> Option<u32> {
    let value = value_representation(actual, parent, |_| {})?;
    if value.dynamic { return None; }
    u32::try_from(if value.boolean { value.bits } else { value.bits.div_ceil(8) }).ok()
}

pub(crate) fn read_constraint(
    target: &str, actual: &str, parent: impl FnMut(&str) -> Option<String>,
) -> Option<ReadConstraint> {
    use ReadConstraint::*;
    if actual.is_empty() || actual.starts_with(['*', '@']) || actual == "ptr" || is_xvaluegroup(actual) {
        return None;
    }
    let constraint = bit_width(target);
    if constraint == Some(BitWidth::Any) {
        return Some(Proven);
    }
    if let Some(bits) = bit_width(actual) {
        return (constraint == Some(bits)).then_some(Proven);
    }
    let mut ancestor = false;
    let value = value_representation(actual, parent, |name| ancestor |= name == target)?;
    let Some(BitWidth::Fixed(bits)) = constraint else {
        return (!value.array && ancestor).then_some(Proven);
    };
    if !value.dynamic {
        return (value.bits == bits).then_some(Proven);
    }
    if !bits.is_multiple_of(value.bits) { return None; }
    Some(if value.boolean {
        BodyLength(bits)
    } else if value.width.is_multiple_of(8) {
        BodyLength(bits / 8)
    } else {
        ConcreteShape
    })
}

pub fn valid_parameter_target(target: &str, reading: bool) -> bool {
    target.split('|').all(|member| !member.starts_with(['*', '@'])
        && (valid_atom(member) || reading && bit_width(member).is_some()))
}

pub fn has_union(expr: &str) -> bool {
    expr.contains('|')
}

pub fn is_plain_kind(ty: &str) -> bool {
    !ty.is_empty()
        && ty.split('|').all(|a| {
            let a = a.trim_start_matches(['*', '@']);
            known_kind(a)
        })
}

pub fn is_xvaluegroup(ty: &str) -> bool {
    matches!(ty, "map" | "struct") || crate::kvkind::is_map_langtype(ty) || ty.starts_with('/')
}

pub fn expand_struct_refs(s: &str) -> String {
    if let Some(inner) = s.strip_prefix("*(").and_then(|rest| rest.strip_suffix(')')) {
        return format!("*{}", expand_struct_refs(inner));
    }
    s.split('|').map(expand_atom).collect::<Vec<_>>().join("|")
}

fn expand_atom(s: &str) -> String {
    if let Some(base) = s.strip_suffix("...") {
        if base.is_empty() || known_kind(base) {
            return s.to_string();
        }
        return format!("{}...", expand_atom(base));
    }
    if let Some(rest) = s.strip_prefix('*') {
        return format!("*{}", expand_atom(rest));
    }
    if let Some(rest) = s.strip_prefix('@') {
        return format!("@{}", expand_atom(rest));
    }
    if s.starts_with('/') {
        return s.to_string();
    }
    if crate::kvkind::is_map_langtype(s) {
        if let Some(closing) = s[1..].find('\'') {
            let key = &s[1..closing + 1];
            let value = &s[closing + 2..];
            return format!("'{key}'{}", expand_struct_refs(value));
        }
        return s.to_string();
    }
    if s.starts_with('[') {
        return s.to_string();
    }
    if let Some(inner) = s.strip_prefix('(').and_then(|r| r.strip_suffix(')')) {
        return expand_struct_refs(inner);
    }
    if !s.ends_with('/') {
        return s.to_string();
    }
    format!("/lib/{s}")
}

fn base_match(s: &str, kind: &str) -> bool {
    s == kind
}

fn fixed_elem_match(e: &str, d: i32) -> bool {
    e == "." || e.parse::<i32>().ok() == Some(d)
}

fn match_shape(s: &str, ndim: i32, dims: &[i32]) -> bool {
    if s.is_empty() {
        return ndim == 1;
    }
    let elems: Vec<&str> = s.split(',').collect();
    let m = elems.len();
    let vpos = elems.iter().position(|e| elem_is_variable(e));
    match vpos {
        None => {
            if ndim as usize != m {
                return false;
            }
            elems
                .iter()
                .enumerate()
                .all(|(i, e)| fixed_elem_match(e, dims[i]))
        }
        Some(vpos) => {
            let f = (m - 1) as i32;
            let rem = ndim - f;
            let ok_rem = match elems[vpos] {
                "?" => rem == 0 || rem == 1,
                "*" => rem >= 0,
                _ => rem >= 1,
            };
            if !ok_rem {
                return false;
            }
            for (i, e) in elems.iter().take(vpos).enumerate() {
                if !fixed_elem_match(e, dims[i]) {
                    return false;
                }
            }
            let suf = m - 1 - vpos;
            for k in 0..suf {
                if !fixed_elem_match(elems[vpos + 1 + k], dims[ndim as usize - suf + k]) {
                    return false;
                }
            }
            true
        }
    }
}

fn match_atom(s: &str, kind: &str, ndim: i32, dims: &[i32]) -> bool {
    if crate::kvkind::is_map_langtype(s) {
        return kind == "map";
    }
    if let Some(rest) = s.strip_prefix('[') {
        let end = match rest.find(']') {
            Some(e) => e,
            None => return false,
        };
        if !match_shape(&rest[..end], ndim, dims) {
            return false;
        }
        return match_atom(&rest[end + 1..], kind, -1, &[]);
    }
    if ndim >= 0 && ndim != 0 {
        return false;
    }
    base_match(s, kind)
}

pub fn match_langtype(expr: &str, kind: &str, ndim: i32, dims: &[i32]) -> bool {
    expr.is_empty()
        || expr
            .split('|')
            .any(|atom| match_atom(atom, kind, ndim, dims))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn valid() {
        for e in [
            "int64",
            "uint8",
            "float32",
            "bool",
            "char/utf8",
            "char/utf32",
            "char/ascii",
            "map",
            "[]float32",
            "[2]float32",
            "[2,3]float32",
            "[2,3,4]float64",
            "[.,768]float32",
            "[.,.]int8",
            "[.]float32",
            "[*]float32",
            "[?,3]float32",
            "[+,3]float32",
            "[2,*]float32",
            "[512,+]float32",
            "int64|float64",
            "[2,3]float32|float32",
            "[]float32|[]float64",
            "bool|char/utf8",
            "int64|map",
            "'[]char/utf8'int64",
            "'[]char/utf32'[]char/utf8",
            "'[]char/utf8''[]char/utf8'int64",
            "'[int64]/[]char/utf8'int64",
            "'[1]bool'int64",
            "'[2]int32'int64",
            "'[2]float64'[]char/utf32",
            "'[12]uint64'int64",
            "struct",
            "/lib/Point/",
            "/lib/geom/Point/",
            "/lib/Node/",
            "/lib/Point/|/lib/Node/",
            "*int64",
            "@int64",
            "@[256,256]uint8",
            "",
            "'[int64]'*/lib/Node/",
            "*",
        ] {
            assert!(valid_langtype(e), "{e} should be valid");
        }
        for e in [
            "''int64",
            "'char/utf8'int64",
            "'int'int64",
            "'[]char/utf8'nope",
            "'[]int32'int64",
            "'[0]int64'int64",
            "'[02]int32'int64",
            "'[13]float64'int64",
            "'[2]char/utf8'int64",
            "'[.]'int64",
            "'[int32,int32]'[]char/utf8",
            "'[float32,float32]'[]char/utf8",
            "'[float32,int8,uint32]'int64",
            "*'[int32,int32]'[]char/utf8",
            "'[int32,]'int64",
            "'[foo,int32]'int64",
            "any...",
            "int64|float64...",
            "[]float32...",
            "[*,+]int64",
            "[?,*]int64",
            "/",
            "/lib/",
            "/lib/Point",
            "/lib//Point/",
            "lib/Point",
            "/lib/Po int",
        ] {
            assert!(!valid_langtype(e), "{e} should be invalid");
        }
        assert!(match_langtype("/lib/Point/", "/lib/Point/", 0, &[]));
        assert!(!match_langtype("/lib/Point/", "/lib/Node/", 0, &[]));
        assert!(match_langtype("'[]char/utf8'int64", "map", 1, &[3]));
    }

    #[test]
    fn quantifiers() {
        assert!(match_langtype("[.]int64", "int64", 1, &[5]));
        assert!(!match_langtype("[.]int64", "int64", 2, &[2, 3]));
        assert!(match_langtype("[*]int64", "int64", 0, &[]));
        assert!(match_langtype("[*]int64", "int64", 3, &[2, 3, 4]));
        assert!(!match_langtype("[+]int64", "int64", 0, &[]));
        assert!(match_langtype("[+]int64", "int64", 2, &[2, 3]));
        assert!(match_langtype("[?,3]int64", "int64", 1, &[3]));
        assert!(match_langtype("[?,3]int64", "int64", 2, &[7, 3]));
        assert!(!match_langtype("[?,3]int64", "int64", 3, &[7, 8, 3]));
        assert!(match_langtype("[512,*]int64", "int64", 1, &[512]));
        assert!(match_langtype("[512,*]int64", "int64", 3, &[512, 8, 8]));
        assert!(!match_langtype("[512,*]int64", "int64", 2, &[7, 8]));
    }

    #[test]
    fn invalid() {
        for e in [
            "int|",
            "|int",
            "int||float64",
            "|",
            "[]",
            "[2]",
            "[?]",
            "[2",
            "2]",
            "[2,]float32",
            "[,2]float32",
            "[2 3]float32",
            "int64*",
            "float64|",
            "int ",
            "float32,float64",
            "int",
            "uint",
            "float",
            "num",
            "char",
            "int4",
            "fp8",
            "fp16",
            "string",
            "charbyte",
            "any",
            "int64|any",
            "[]any",
            "*any",
        ] {
            assert!(!valid_langtype(e), "{e} should be invalid");
        }
    }

    #[test]
    fn matching() {
        let cases = [
            ("int64", "int64", 0, &[][..], true),
            ("int64", "float64", 0, &[], false),
            ("", "map", 0, &[], true),
            ("", "int4", 0, &[], true),
            ("", "int64", 0, &[], true),
            ("char/utf8", "char/utf8", 0, &[], true),
            ("char/utf8", "char/utf32", 0, &[], false),
            ("int64|float64", "float64", 0, &[], true),
            ("int64|float64", "bool", 0, &[], false),
            ("[]float32", "float32", 1, &[5], true),
            ("[]float32", "float32", 2, &[2, 3], false),
            ("[]float32", "float32", 0, &[], false),
            ("[2,3]float32", "float32", 2, &[2, 3], true),
            ("[2,3]float32", "float32", 2, &[2, 4], false),
            ("[.,768]float32", "float32", 2, &[100, 768], true),
            ("[.,768]float32", "float32", 2, &[100, 512], false),
            ("[2,3]float32|float32", "float32", 0, &[], true),
            ("[2,3]float32|float32", "float64", 0, &[], false),
            ("[]float32|[]float64", "float64", 1, &[10], true),
            ("bool|char/utf8", "char/utf8", 0, &[], true),
            ("int64|map", "int64", 0, &[], true),
        ];
        for (expr, kind, ndim, dims, want) in cases {
            let got = match_langtype(expr, kind, ndim, dims);
            assert_eq!(
                got, want,
                "match_langtype({expr}, {kind}, ndim={ndim}, dims={dims:?})"
            );
        }
    }
}
