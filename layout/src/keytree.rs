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
