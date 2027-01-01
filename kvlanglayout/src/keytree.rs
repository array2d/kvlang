pub const RUNTIME_MEMBER_SEP: &str = "\u{2025}";
pub const SEG_LABELS: &str = "labels";
pub const SEG_INFERRED: &str = "inferred";
pub const SEG_CRASH_RESUME: &str = "crash_resume";
pub const FUNCTION_SOURCE: &str = ".src";

pub const LIB_ROOT: &str = "/lib";

pub fn lib_symbol(name: &str) -> String {
    format!("{LIB_ROOT}/{name}")
}

pub fn qualified_name(package: &str, name: &str) -> String {
    if package.is_empty() { name.to_owned() } else { format!("{package}/{name}") }
}

pub fn lib_func(package: &str, name: &str) -> String {
    lib_symbol(&qualified_name(package, name))
}

pub fn lib_text_dir(function: &str) -> String {
    format!("{}/.text/", function.trim_end_matches('/'))
}

pub fn lib_rwfunc_anchor(function: &str) -> String {
    format!("{}@[2]int32:0,0", lib_text_dir(function))
}

pub(crate) fn display_member(name: &str) -> String {
    match name.strip_prefix("@[2]int32:") {
        Some(coordinate) if !coordinate.ends_with('/') => format!("[{coordinate}]"),
        _ => name.to_owned(),
    }
}

pub fn lib_parameter_dir(function: &str) -> String {
    format!("{}/.param/", function.trim_end_matches('/'))
}

pub fn lib_target(function: &str) -> String {
    format!("{}/.target", function.trim_end_matches('/'))
}

pub fn lib_source(function: &str) -> String {
    format!("{}/{FUNCTION_SOURCE}", function.trim_end_matches('/'))
}

pub fn lib_labels_dir(pkg: &str, name: &str) -> String {
    format!("{}/{RUNTIME_MEMBER_SEP}{SEG_LABELS}/", lib_func(pkg, name))
}

pub fn lib_label(pkg: &str, name: &str, label: &str) -> String {
    format!("{}{label}", lib_labels_dir(pkg, name))
}

pub fn split_member(path: &str) -> Option<(&str, &str)> {
    let boundary = path.find('/')? + 1;
    (boundary > 1 && boundary < path.len() && !path.starts_with('"')).then(|| path.split_at(boundary))
}

pub(crate) fn map_member_path(kind: &str, segment: &str) -> Result<String, String> {
    let member = segment.trim_end_matches('/');
    let invalid = || format!("TypeError: invalid {kind} map key {member:?}");
    let suffix = match kind {
        "[]char/ascii" if !member.is_ascii() => return Err(invalid()),
        "[]char/ascii" | "[]char/utf8" | "[]char/utf32" => {
            use std::fmt::Write;
            let mut text = String::new();
            for character in member.chars() {
                if character == '%' || (text.is_empty() && character == '@') || character.is_ascii_control() {
                    write!(text, "%{:02X}", character as u32).unwrap();
                } else {
                    text.push(character);
                }
            }
            text
        }
        _ => {
            let (shape, element, values) = match crate::langtype::array_key(kind) {
                Some(element) => {
                    let values = member.strip_prefix('[').and_then(|s| s.strip_suffix(']')).ok_or_else(invalid)?;
                    (&kind[..kind.len() - element.len()], element, values)
                }
                None => ("", kind, member),
            };
            let encode = |name: &str, bits: fn(&str) -> Result<String, std::num::ParseFloatError>| {
                let words = values.split(',').map(bits).collect::<Result<Vec<_>, _>>().map_err(|_| invalid())?;
                Ok::<_, String>(format!("@{shape}{name}:{}", words.join(",")))
            };
            match element {
                "float32" => encode("float32.e8m23", |s| Ok(format!("0x{:08X}", s.parse::<f32>()?.to_bits())))?,
                "float64" => encode("float64.e11m52", |s| Ok(format!("0x{:016X}", s.parse::<f64>()?.to_bits())))?,
                _ => format!("@{kind}:{values}"),
            }
        }
    };
    let end = if segment.ends_with('/') { "/" } else { "" };
    let encoded = crate::ffi::binary_path(&format!("/{suffix}{end}")).map_err(|_| invalid())?;
    Ok(crate::ffi::pointer_text(&encoded)[1..].to_string())
}
