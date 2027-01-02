use std::path::{Path, PathBuf};

fn repository_root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .expect("kvlanglayout crate must sit directly under the repository root")
        .to_path_buf()
}

pub struct TempDirectory(PathBuf);

impl TempDirectory {
    pub fn new(tag: &str) -> Self {
        let directory = repository_root()
            .join("workspace")
            .join("tmp")
            .join("layout-tests")
            .join(format!("{tag}_{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&directory);
        std::fs::create_dir_all(&directory).expect("create test temporary directory");
        TempDirectory(directory)
    }

    pub fn dsn(&self) -> String {
        format!("shm://{}", self.join("store").display())
    }

    pub fn join(&self, name: &str) -> PathBuf {
        self.0.join(name)
    }
}

impl Drop for TempDirectory {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

pub fn declare(library: &mut kvlanglayout::Kv, signature: &str) {
    let declaration = kvlanglayout::parser::parse_rwkernel_declaration(signature).unwrap();
    kvlanglayout::code::declare_rwkernel(library, &declaration.sig, true).unwrap();
}

pub fn rwkernel_signature(path: &Path) -> kvlanglayout::ast::FuncSig {
    let source = std::fs::read_to_string(path).unwrap();
    let header = source.lines().next().unwrap().strip_prefix("// ").unwrap();
    kvlanglayout::parser::parse_rwkernel_declaration(header).unwrap().sig
}

pub fn load_signatures(library: &mut kvlanglayout::Kv, names: &[&str]) {
    for name in names {
        let signature = rwkernel_signature(&repository_root().join(format!("rwkernel/{name}.c")));
        kvlanglayout::code::declare_rwkernel(library, &signature, true).unwrap();
    }
}

pub fn load_print(library: &mut kvlanglayout::Kv) {
    load_signatures(library, &["stdio/_write", "stdio/_writeerror"]);
    load_print_functions(library);
}

pub fn load_print_functions(library: &mut kvlanglayout::Kv) {
    for (source, english) in [
        (include_str!("../../../stdlib/stdio/print.kv"), include_str!("../../../stdlib/English/stdio.kv")),
        (include_str!("../../../stdlib/print.kv"), include_str!("../../../stdlib/English/English.kv")),
    ] {
        kvlanglayout::standard_library::compile(library, Some(source), &[english]).unwrap();
    }
}
