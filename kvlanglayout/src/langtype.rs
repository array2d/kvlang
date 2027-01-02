fn known_kind(kind: &str) -> bool {
    scalar_bits(kind).is_some() || matches!(kind, "map" | "ptr" | "rwkernel" | "rwfunc" | "scope" | "struct")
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

pub(crate) fn named_element(target: &str) -> Option<&str> {
    let name = match target.strip_prefix('[') {
        Some(array) => {
            let (dimensions, element) = array.split_once(']')?;
            Shape::parse(dimensions)?;
            element
        }
        None => target,
    };
    (!known_kind(name) && !matches!(name, "bit" | "any" | "typedpath" | "index") && name.split('/').all(|part| {
        part.starts_with(char::is_alphabetic)
            && part.chars().all(|character| character == '_' || character.is_alphanumeric())
    })).then_some(name)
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
        if Shape::parse(&rest[..end]).is_none() {
            return false;
        }
        let base = &rest[end + 1..];
        return known_kind(base);
    }
    known_kind(s)
}

fn valid_scalar(kind: &str) -> bool {
    kind == "bool" || super::builtin::is_num_kind(kind)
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
        "bool" | "char/utf8" | "char/ascii" => 8,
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
    PackedBits(u64),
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

#[derive(PartialEq, Eq)]
struct Representation {
    array: bool,
    dynamic: bool,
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
    visit(element);
    let width = representation(element, parent, visit).ok()?;
    let mut bits = width;
    let mut dynamic = false;
    if let Some(dimensions) = shape {
        for axis in Shape::parse(dimensions)?.axes {
            match axis {
                Some(length) => bits = bits.checked_mul(length)?,
                None => dynamic = true,
            }
        }
    }
    Some(Representation { array: shape.is_some(), dynamic: dynamic && bits != 0, width, bits })
}

impl Representation {
    fn bytes(&self) -> Option<u32> {
        if self.dynamic { return None; }
        u32::try_from(self.bits.div_ceil(8)).ok()
    }
}

pub(crate) fn reinterpret_target(source: &str, target: &str) -> String {
    if let (Some((shape, _)), Some((_, element))) = (source.split_once(']'), target.split_once(']')) {
        let concrete = format!("{shape}]{element}");
        if array_accepts(target, &concrete) { return concrete; }
    }
    target.to_owned()
}

pub(crate) fn can_reinterpret(
    source: &str, target: &str, mut parent: impl FnMut(&str) -> Option<String>, body: Option<&[u8]>,
) -> bool {
    fn shape(kind: &str) -> Option<&str> { kind.split_once(']').map(|(dimensions, _)| dimensions) }
    if shape(source) != shape(target) { return false; }
    let Some(current) = value_representation(source, &mut parent, |_| {}) else { return false; };
    let Some(size) = current.bytes() else { return false; };
    let mut boolean = false;
    let next = value_representation(target, parent, |name| boolean |= name == "bool");
    next == Some(current) && body.is_none_or(|bytes|
        bytes.len() == size as usize && (!boolean || bytes.iter().all(|&value| value <= 1)))
}

pub(crate) fn value_size(actual: &str, parent: impl FnMut(&str) -> Option<String>) -> Option<(u64, u32)> {
    let value = value_representation(actual, parent, |_| {})?;
    Some((value.bits, value.bytes()?))
}

pub(crate) fn read_constraint(
    target: &str, actual: &str, parent: impl FnMut(&str) -> Option<String>,
) -> Option<ReadConstraint> {
    use ReadConstraint::*;
    if actual.is_empty() || actual.starts_with(['*', '@']) || matches!(actual, "ptr" | "rwfunc" | "rwkernel" | "scope") || is_xvaluegroup(actual) {
        return None;
    }
    let constraint = bit_width(target);
    if constraint == Some(BitWidth::Any) {
        return Some(Proven);
    }
    if let Some(bits) = bit_width(actual) {
        return (constraint == Some(bits)).then_some(Proven);
    }
    if constraint.is_none() && target.starts_with('[') {
        return array_accepts(target, actual).then_some(Proven);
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
    Some(if value.width.is_multiple_of(8) {
        BodyLength(bits / 8)
    } else {
        PackedBits(bits)
    })
}

pub fn valid_parameter_target(target: &str) -> bool {
    target.split('|').all(|member| !member.starts_with(['*', '@'])
        && (valid_atom(member) || bit_width(member).is_some()))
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

pub(crate) fn is_scalar(ty: &str) -> bool {
    !is_xvaluegroup(ty) && (!ty.starts_with('[') || bit_width(ty).is_some())
}

pub fn is_xvaluegroup(ty: &str) -> bool {
    matches!(ty, "map" | "struct" | "index") || crate::kvkind::is_map_langtype(ty) || ty.starts_with('/')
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

struct Shape {
    axes: Vec<Option<u64>>,
    variable: Option<usize>,
    minimum: usize,
    maximum: usize,
}

impl Shape {
    fn fixed(axes: Vec<Option<u64>>) -> Self {
        Self { minimum: axes.len(), maximum: axes.len(), axes, variable: None }
    }

    fn parse(text: &str) -> Option<Self> {
        let mut axes = Vec::new();
        let mut repeat = None;
        for axis in text.split(',') {
            let length = match axis {
                "." => None,
                "" if text.is_empty() => None,
                "?" | "+" | "*" if repeat.is_none() => {
                    repeat = Some((axes.len(), axis));
                    None
                }
                _ if axis.bytes().all(|digit| digit.is_ascii_digit()) => Some(axis.parse().ok()?),
                _ => return None,
            };
            axes.push(length);
        }
        let Some((index, symbol)) = repeat else { return Some(Self::fixed(axes)); };
        Some(Self {
            minimum: axes.len() - usize::from(symbol != "+"),
            maximum: if symbol == "?" { axes.len() } else { usize::MAX },
            variable: Some(index),
            axes,
        })
    }

    fn guaranteed(&self, offset: usize, from_end: bool) -> Option<u64> {
        let index = if from_end { self.axes.len() - 1 - offset } else { offset };
        let length = self.axes[index]?;
        let Some(variable) = self.variable else { return Some(length); };
        if (index < variable) != from_end { return Some(length); }
        if self.maximum == usize::MAX { return None; }
        let omitted = if from_end { index - 1 } else { index + 1 };
        (self.axes[omitted] == Some(length)).then_some(length)
    }

    fn accepts(&self, actual: &Self) -> bool {
        self.minimum <= actual.minimum && actual.maximum <= self.maximum &&
            self.axes.iter().enumerate().all(|(index, length)| {
                let Some(expected) = length else { return true; };
                let from_end = self.variable.is_some_and(|variable| index > variable);
                let offset = if from_end { self.axes.len() - 1 - index } else { index };
                actual.guaranteed(offset, from_end) == Some(*expected)
            })
    }
}

fn match_atom(target: &str, element: &str, shape: &Shape) -> bool {
    match target.strip_prefix('[').and_then(|text| text.split_once(']')) {
        Some((pattern, kind)) => kind == element && Shape::parse(pattern).is_some_and(|expected| expected.accepts(shape)),
        None => shape.maximum == 0 && target == element,
    }
}

pub(crate) fn indexed_element<'a>(array: &'a str, indices: &[String]) -> Result<&'a str, String> {
    let invalid = || format!("TypeError: invalid index count {} for {array}", indices.len());
    let (axes, element) = array.trim_start_matches('*').strip_prefix('[')
        .and_then(|text| text.split_once(']')).ok_or_else(invalid)?;
    let shape = Shape::parse(axes).ok_or_else(invalid)?;
    if indices.is_empty() || !(shape.minimum..=shape.maximum).contains(&indices.len()) {
        return Err(invalid());
    }
    for (axis, index) in indices.iter().enumerate() {
        let Ok(value) = index.parse::<i128>() else { continue };
        let remaining = indices.len() - axis;
        let bound = match shape.variable {
            Some(start) if remaining < shape.axes.len() - start => shape.axes[shape.axes.len() - remaining],
            Some(start) if axis >= start => None,
            _ => shape.axes[axis],
        };
        if value < 0 || bound.is_some_and(|size| value >= i128::from(size)) {
            return Err(format!("TypeError: index {value} out of range for axis {axis} of {array}"));
        }
    }
    Ok(element)
}

pub(crate) fn array_accepts(declared: &str, actual: &str) -> bool {
    match actual.strip_prefix('[').and_then(|text| text.split_once(']')) {
        Some((shape, element)) => Shape::parse(shape).is_some_and(|axes| match_atom(declared, element, &axes)),
        None => match_atom(declared, actual, &Shape::fixed(Vec::new())),
    }
}

pub fn match_langtype(expr: &str, kind: &str, ndim: i32, dims: &[i32]) -> bool {
    if expr.is_empty() { return true; }
    if ndim < 0 || ndim as usize != dims.len() || dims.iter().any(|length| *length < 0) { return false; }
    let shape = Shape::fixed(dims.iter().map(|&length| Some(length as u64)).collect());
    expr.split('|').any(|atom| {
        if crate::kvkind::is_map_langtype(atom) { kind == "map" } else { match_atom(atom, kind, &shape) }
    })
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
