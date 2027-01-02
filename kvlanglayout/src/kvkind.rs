use super::ffi;

pub const KIND_CHAR: &str = "char/utf32";

pub const KIND_DEF_STRUCT: &str = "def struct";

pub const KIND_RWKERNEL: &str = "rwkernel";
pub const KIND_RWFUNC: &str = "rwfunc";
pub const KIND_DEF_RWKERNEL: &str = "def rwkernel";
pub const KIND_DEF_LANGTYPE: &str = "def langtype";


pub fn is_none(data: &[u8]) -> bool {
    data.is_empty()
}

pub fn is_map_langtype(kx: &str) -> bool {
    kx.starts_with('\'')
}

pub fn parse_langtype(kx: &str) -> (Vec<i32>, String) {
    debug_assert!(
        !is_map_langtype(kx),
        "parse_langtype received a map langtype {kx:?}; the caller must ask is_map_langtype first"
    );
    if kx.starts_with('[') {
        match kx.find(']') {
            Some(end) => {
                let inner = &kx[1..end];
                if inner.split(',').all(|d| {
                    let d = d.trim();
                    d.is_empty() || d == "?" || d.parse::<i32>().is_ok()
                }) {
                    return (
                        inner
                            .split(',')
                            .filter(|d| !d.is_empty())
                            .map(|d| d.parse().unwrap_or(0))
                            .collect(),
                        kx[end + 1..].to_string(),
                    );
                }
                (Vec::new(), kx.to_string())
            }
            None => (Vec::new(), kx.to_string()),
        }
    } else {
        (Vec::new(), kx.to_string())
    }
}

pub fn langtype(data: &[u8], lt: &str) -> String {
    if data.is_empty() {
        String::new()
    } else {
        lt.to_string()
    }
}

pub fn kind(data: &[u8], lt: &str) -> String {
    if data.is_empty() {
        return String::new();
    }
    parse_langtype(lt).1
}

pub fn is_ptr(data: &[u8], langtype: &str) -> bool {
    !data.is_empty() && ffi::langtype_is_pointer(langtype)
}

pub fn array_len(data: &[u8], lt: &str) -> i32 {
    if data.is_empty() {
        return 0;
    }
    let dims = parse_langtype(lt).0;
    if dims.is_empty() {
        1
    } else {
        dims.iter().product()
    }
}

pub fn body<'a>(data: &'a [u8]) -> &'a [u8] {
    ffi::xh_body_slice(data)
}

pub fn ptr_target(data: &[u8]) -> Option<String> {
    let path = body(data);
    (!path.is_empty()).then(|| ffi::pointer_text(path))
}

pub fn value_string(data: &[u8]) -> String {
    String::from_utf8_lossy(body(data)).into_owned()
}

pub(crate) const DISPLAY_LIMIT: usize = 200;

fn display_numeric_array(langtype: &str, dimensions: &[i32], element: &str, bytes: &[u8]) -> String {
    let width = match element {
        "bool" => 1,
        "float32" => 4,
        "float64" => 8,
        _ => crate::builtin::int_kind_width(element) as usize / 8,
    };
    let size = dimensions.iter().try_fold(width, |size, &axis| {
        size.checked_mul(usize::try_from(axis).ok()?)
    });
    if bytes.len() % width != 0 || (!dimensions.is_empty() && size != Some(bytes.len())) {
        return format!("error: {langtype} has {} bytes", bytes.len());
    }
    display_values(langtype, bytes.chunks_exact(width).map(|value| plain_value(element, value)))
}

fn display_values(langtype: &str, values: impl Iterator<Item = String>) -> String {
    let mut result = format!("{langtype}:[");
    for (index, value) in values.enumerate() {
        if index > 0 {
            result.push(',');
        }
        if result.len() >= DISPLAY_LIMIT {
            result.push('…');
            break;
        }
        result.push_str(&value);
    }
    result.push(']');
    result
}

pub fn display(data: &[u8], lt: &str) -> String {
    if data.is_empty() {
        return "None".to_string();
    }
    if is_map_langtype(lt) {
        return lt.to_string();
    }
    let (dimensions, k) = parse_langtype(lt);
    if lt.starts_with('[') && (k == "bool" || crate::builtin::is_num_kind(&k)) {
        return display_numeric_array(lt, &dimensions, &k, body(data));
    }
    if k.is_empty() {
        return "None".to_string();
    }
    if k == KIND_DEF_LANGTYPE {
        return format!("{k}:{}", crate::ast::param_decl(&def_param_full(data).expect("invalid parameter")));
    }
    let b = body(data);
    if ffi::langtype_is_pointer(lt) {
        return match ptr_target(data) {
            Some(path) => format!("→{path}:{k}"),
            None => "None".to_string(),
        };
    }
    if crate::langtype::named_element(lt).is_some() || matches!(k.as_str(), "float16" | "bfloat16") {
        return display_values(lt, b.iter().map(|byte| format!("0x{byte:02x}")));
    }
    let value = plain_value(&k, b);
    if is_char_kind(&k) {
        return format!("{k}:{}", crate::ast::escape_string(&value));
    }
    format!("{k}:{value}")
}

fn le_u32(b: &[u8]) -> u32 {
    b.iter()
        .take(4)
        .enumerate()
        .fold(0, |a, (i, &x)| a | ((x as u32) << (8 * i)))
}
fn le_u64(b: &[u8]) -> u64 {
    b.iter()
        .take(8)
        .enumerate()
        .fold(0u64, |a, (i, &x)| a | ((x as u64) << (8 * i)))
}
fn fmt_float(v: f64) -> String {
    let s = format!("{v}");
    if !v.is_finite() || s.contains('.') {
        s
    } else {
        format!("{s}.0")
    }
}
fn arr<const N: usize>(b: &[u8]) -> [u8; N] {
    let mut a = [0u8; N];
    let n = b.len().min(N);
    a[..n].copy_from_slice(&b[..n]);
    a
}

fn plain_value(k: &str, b: &[u8]) -> String {
    match k {
        "bool" => (b.first().copied().unwrap_or(0) != 0).to_string(),
        "int8" => (b.first().map(|&x| x as i8).unwrap_or(0) as i64).to_string(),
        "int16" => (i16::from_le_bytes(arr(b)) as i64).to_string(),
        "int32" => (i32::from_le_bytes(arr(b)) as i64).to_string(),
        "int64" => i64::from_le_bytes(arr(b)).to_string(),
        "uint8" => b.first().copied().unwrap_or(0).to_string(),
        "uint16" => u16::from_le_bytes(arr(b)).to_string(),
        "uint32" => le_u32(b).to_string(),
        "uint64" => le_u64(b).to_string(),
        "float32" => fmt_float(f32::from_le_bytes(arr(b)) as f64),
        "float64" => fmt_float(f64::from_le_bytes(arr(b))),
        "char/utf8" | "char/ascii" => String::from_utf8_lossy(b).into_owned(),
        "char/utf32" => b
            .chunks(4)
            .map(|c| char::from_u32(le_u32(c)).unwrap_or('\u{FFFD}'))
            .collect(),
        "rwkernel" | "rwfunc" | "def rwkernel" => {
            let (nr, nw, dynamic) = if b.len() >= 5 {
                (
                    u16::from_le_bytes([b[0], b[1]]),
                    u16::from_le_bytes([b[2], b[3]]),
                    b[4] & 1 != 0,
                )
            } else {
                (0, 0, false)
            };
            let sig = slot_text(b);
            let var = if dynamic { "..." } else { "" };
            if (nr == 0 && nw == 0) || b.get(4) == Some(&PARAMETER_REFERENCE) {
                sig.replace('\0', ":")
            } else {
                format!("(nr={nr},nw={nw}{var}) {sig}")
            }
        }
        _ => String::from_utf8_lossy(b).into_owned(),
    }
}

pub fn is_char_kind(k: &str) -> bool {
    k.starts_with("char/") && crate::langtype::scalar_bits(k).is_some()
}


fn counts_body(nr: i32, nw: i32, flags: u8) -> Result<Vec<u8>, String> {
    let mut raw = Vec::with_capacity(5);
    let nr = u16::try_from(nr).map_err(|_| format!("read count {nr} exceeds 65535"))?;
    let nw = u16::try_from(nw).map_err(|_| format!("write count {nw} exceeds 65535"))?;
    raw.extend_from_slice(&nr.to_le_bytes());
    raw.extend_from_slice(&nw.to_le_bytes());
    raw.push(flags);
    Ok(raw)
}

pub(crate) const FORWARD_READS: u8 = 16;
pub(crate) const INDIRECT_BINDINGS: u8 = 2;
pub(crate) const INITIALIZER: u8 = 4;
const PARAMETER_REFERENCE: u8 = 8;

pub(crate) fn call_body(nr: i32, nw: i32, flags: u8, name: &str) -> Result<Vec<u8>, String> {
    let mut raw = counts_body(nr, nw, flags)?;
    raw.extend_from_slice(name.as_bytes());
    Ok(raw)
}

pub(crate) fn slot_body(name: &str, langtype: &str) -> Vec<u8> {
    let mut raw = Vec::with_capacity(6 + name.len() + langtype.len());
    let target = name.strip_prefix('*').unwrap_or(name);
    if let Some(reference) = target.strip_prefix("[0,") {
        let (index, member) = reference.split_once(']').expect("parameter coordinate");
        let column: i32 = index.parse().expect("parameter column");
        assert!(column != 0 && column.unsigned_abs() <= u16::MAX.into());
        raw.extend_from_slice(&column.to_le_bytes());
        raw.push(PARAMETER_REFERENCE);
        if name.starts_with('*') {
            raw.push(b'*');
        }
        raw.extend_from_slice(member.as_bytes());
    } else {
        raw.extend_from_slice(&[0; 5]);
        raw.extend_from_slice(name.as_bytes());
    }
    if !langtype.is_empty() {
        raw.push(0);
        raw.extend_from_slice(langtype.as_bytes());
    }
    raw
}

pub fn new_def_rwkernel(kv: &mut ffi::Kv, key: &str, nr: i32, nw: i32, dynamic: bool, source: &str) -> Result<(), String> {
    let header = call_body(nr, nw, dynamic.into(), source)?;
    ffi::xvalue_to_wire(kv, key, KIND_DEF_RWKERNEL, &header)
}

pub(crate) const OPTIONAL: u8 = 1;
pub(crate) const READ_WRITE: u8 = 2;
const POINTER: u8 = 4;
pub(crate) const REQUIRED_READ: u8 = 8;
pub(crate) const CONDITIONAL_WRITE: u8 = 128;
const VARIADIC_INPUT: u8 = 16;
pub(crate) const WRITTEN_FIRST: u8 = READ_WRITE | 16;
const SCOPE_SHIFT: u8 = 5;

pub(crate) fn effect_flags(parameter: &crate::ast::Param) -> u8 {
    let Some(effect) = parameter.effect else { return 0 };
    (u8::from(parameter.reads_output()) * READ_WRITE)
        | (u8::from(effect.requires_read()) * REQUIRED_READ)
        | (u8::from(effect.writes() && !effect.requires_write()) * CONDITIONAL_WRITE)
}

pub(crate) fn parameter_flags(parameter: &crate::ast::Param) -> u8 {
    effect_flags(parameter)
        | (u8::from(parameter.by_ref.starts_with('*')) * POINTER)
        | (u8::from(parameter.optional) * OPTIONAL)
        | (u8::from(parameter.ty.ends_with("...")) * VARIADIC_INPUT)
        | (u8::from(parameter.effect.is_some_and(|effect| effect.reads() && effect.initializes())
            && crate::langtype::is_scalar(&parameter.ty)) * WRITTEN_FIRST)
        | ((parameter.scope as u8) << SCOPE_SHIFT)
}

pub(crate) fn parameter_body(parameter: &crate::ast::Param) -> Vec<u8> {
    let mut raw = vec![parameter_flags(parameter)];
    raw.extend_from_slice(parameter.value_type().as_bytes());
    raw.push(0);
    raw.extend_from_slice(parameter.name.as_bytes());
    raw
}

pub fn def_param_full(data: &[u8]) -> Option<crate::ast::Param> {
    use crate::ast::{Param, PathScope};
    let (&flags, payload) = body(data).split_first()?;
    let (value, name) = std::str::from_utf8(payload).ok()?.split_once('\0')?;
    let reference = if flags & POINTER == 0 { "" } else { "*" };
    let ty = value.trim_start_matches(['*', '@']);
    let by_ref = format!("{reference}{}", &value[..value.len() - ty.len()]);
    let scope = [PathScope::Value, PathScope::Key, PathScope::Children, PathScope::Tree];
    Some(Param {
        name: name.to_owned(),
        scope: *scope.get(((flags >> SCOPE_SHIFT) & 3) as usize)?,
        ty: if flags & (READ_WRITE | VARIADIC_INPUT) == VARIADIC_INPUT { format!("{ty}...") } else { ty.to_owned() },
        by_ref,
        optional: flags & OPTIONAL != 0,
        effect: crate::effects::Effect::decode(flags),
    })
}

pub fn new_struct(kv: &mut ffi::Kv, key: &str) -> Result<(), String> {
    ffi::xvalue_to_wire(kv, key, KIND_DEF_STRUCT, &[])
}

pub fn new_rwfunc_dir(kv: &mut ffi::Kv, key: &str) -> Result<(), String> {
    ffi::xvalue_to_wire(kv, key, KIND_RWFUNC, &[])
}

pub(crate) fn signature_body(function: &crate::ast::Func) -> Result<Vec<u8>, String> {
    let signature = &function.sig;
    let flags = if function.declaration.is_none() { INITIALIZER } else { signature.dynamic().into() };
    counts_body(signature.num_reads(), signature.num_writes(), flags)
}

pub fn rwfunc_num_reads(body: &[u8]) -> i32 {
    if body.len() < 2 {
        return 0;
    }
    u16::from_le_bytes([body[0], body[1]]) as i32
}

pub fn rwfunc_num_writes(body: &[u8]) -> i32 {
    if body.len() < 4 {
        return 0;
    }
    u16::from_le_bytes([body[2], body[3]]) as i32
}

pub fn counts(data: &[u8]) -> (i32, i32, bool) {
    if data.is_empty() {
        return (0, 0, false);
    }
    let b = body(data);
    if b.len() >= 5 {
        (
            u16::from_le_bytes([b[0], b[1]]) as i32,
            u16::from_le_bytes([b[2], b[3]]) as i32,
            b[4] & 1 != 0,
        )
    } else {
        (0, 0, false)
    }
}

pub fn plain(data: &[u8], lt: &str) -> String {
    if data.is_empty() {
        return String::new();
    }
    let (_, k) = parse_langtype(lt);
    plain_value(&k, body(data))
}

pub fn slot_text(bytes: &[u8]) -> String {
    let text = String::from_utf8_lossy(&bytes[5.min(bytes.len())..]);
    if bytes.get(4) != Some(&PARAMETER_REFERENCE) {
        return text.into_owned();
    }
    let column = i32::from_le_bytes(bytes[..4].try_into().unwrap());
    match text.strip_prefix('*') {
        Some(suffix) => format!("*[0,{column}]{suffix}"),
        None => format!("[0,{column}]"),
    }
}

pub fn write_slot_name(data: &[u8]) -> (String, String) {
    let mut name = slot_text(body(data));
    let Some(end) = name.find('\0') else { return (name, String::new()) };
    let kind = name.split_off(end + 1);
    name.truncate(end);
    (name, kind)
}

pub fn rwkernel_sig(data: &[u8]) -> String {
    let mut name = slot_text(body(data));
    if let Some(end) = name.find('\0') {
        name.truncate(end);
    }
    name
}

#[cfg(test)]
mod map_langtype_tests {
    use super::{is_map_langtype, parse_langtype};


    #[test]
    fn legal_map_types_are_map() {
        for text in [
            "'int64'int64",
            "'[]char/utf8'int64",
            "'[]char/utf32'int64",
            "'[int64]'int64",
            "'[int64]/[]char/utf8'int64",
            "'bool'int64",
        ] {
            assert!(is_map_langtype(text), "expected map: {text}");
        }
    }

    #[test]
    fn non_map_types_are_not_map() {
        for text in ["[]char/utf8", "[2]float64", "int64", "char/utf32"] {
            assert!(!is_map_langtype(text), "expected non-map: {text}");
        }
    }

    #[test]
    fn illegal_map_spellings_are_recognized_as_map_but_rejected_downstream() {
        for text in [
            "''int64",
            "''int64'int64",
            "'int64'",
            "'int64",
            "'foo'int64",
        ] {
            assert!(
                is_map_langtype(text),
                "starts with quote, so it is map-shaped: {text}"
            );
        }
        assert!(!is_map_langtype("int64'int64"));
    }

    #[test]
    fn utf8_and_utf32_formatters_yield_the_same_access_key() {
        assert!(is_map_langtype("'[]char/utf8'int64"));
        assert!(is_map_langtype("'[]char/utf32'int64"));
    }

    #[test]
    fn parse_langtype_never_receives_a_map_type() {
        let (dims, base) = parse_langtype("[2]float64");
        assert_eq!(dims, vec![2]);
        assert_eq!(base, "float64");
    }
}
