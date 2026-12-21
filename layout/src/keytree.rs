pub const RUNTIME_MEMBER_SEP: &str = "\u{2025}";
pub const SEG_LABELS: &str = "labels";
pub const SEG_PATH_SCOPES: &str = "path_scopes";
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
    format!("{}[0,0]", lib_text_dir(function))
}

pub fn lib_parameter_dir(function: &str) -> String {
    format!("{}/.param/", function.trim_end_matches('/'))
}

pub fn lib_source(function: &str) -> String {
    format!("{}/{FUNCTION_SOURCE}", function.trim_end_matches('/'))
}

pub fn lib_path_scopes(base: &str) -> String {
    format!("{base}/{RUNTIME_MEMBER_SEP}{SEG_PATH_SCOPES}")
}

pub fn lib_labels_dir(pkg: &str, name: &str) -> String {
    format!("{}/{RUNTIME_MEMBER_SEP}{SEG_LABELS}/", lib_func(pkg, name))
}

pub fn lib_label(pkg: &str, name: &str, label: &str) -> String {
    format!("{}{label}", lib_labels_dir(pkg, name))
}

pub fn member(base: &str, name: &str) -> String {
    format!("{base}/{name}")
}
