use kvlanglayout::{
    ast::{self, FuncSig, RwkernelDecl},
    code::{check_library_names, declare_rwkernel, matches_cell, next_ctime, same_parameters, unchanged_declaration},
    ffi, keytree, kvkind, parser, Kv,
};
use std::collections::{BTreeMap, HashMap};
use std::path::Path;

pub const SOURCE_DIGEST: u8 = 11;

#[derive(Default)]
struct Implementations<'a> {
    signatures: HashMap<String, &'a FuncSig>,
    sources: HashMap<(String, &'a str), &'static str>,
}

fn architecture_scopes(target: &str) -> impl Iterator<Item = &str> {
    std::iter::successors(Some(target), |path| path.rsplit_once('/').map(|(scope, _)| scope))
}

fn implementation_languages<'a>(
    kv: &'a Kv,
    name: &str,
    architecture: &str,
) -> impl Iterator<Item = &'static str> + 'a {
    let scope = format!("/lib/{name}/.implementation/{architecture}");
    ast::RWKERNEL_LANGUAGES
        .into_iter()
        .filter(move |language| !kv.get_one(&format!("{scope}/{language}/target")).is_empty())
}

impl<'a> Implementations<'a> {
    fn add(
        &mut self,
        declaration: &'a RwkernelDecl,
        language: &'static str,
        store: Option<&Kv>,
    ) -> Result<(), String> {
        let name = declaration.sig.name.clone();
        let architecture = declaration.architecture.as_str();
        let conflict = |other| format!("{name}: ambiguous implementations on {architecture}: {other} and {language}");
        if let Some(other) = self.sources.insert((name.clone(), architecture), language) {
            return Err(if other == language {
                format!("{name}: duplicate definition of {language} implementation on {architecture}")
            } else {
                conflict(other)
            });
        }
        if let Some(kv) = store {
            if let Some(other) = implementation_languages(kv, &name, architecture).find(|other| *other != language) {
                return Err(conflict(other));
            }
        }
        if let Some(first) = self.signatures.get(&name) {
            if !same_parameters(first, &declaration.sig) {
                return Err(format!("{name}: conflicting rwkernel declaration on {architecture}"));
            }
            return Ok(());
        }
        if let Some(kv) = store {
            unchanged_declaration(kv, &declaration.sig, true)?;
        }
        self.signatures.insert(name, &declaration.sig);
        Ok(())
    }
}

fn local_header(line: &str) -> Option<&str> {
    let directive = line.trim_start().strip_prefix('#')?.trim_start();
    let filename = directive.strip_prefix("include")?.trim_start().strip_prefix('"')?;
    Some(filename.split_once('"')?.0)
}

fn collect_headers(
    load: &impl Fn(&Path) -> std::io::Result<String>,
    path: &Path,
    source: &str,
    directory: &str,
    files: &mut BTreeMap<String, String>,
) -> Result<(), String> {
    for include in source.lines().filter_map(local_header) {
        if include == "kvlang_runtime.h" {
            continue;
        }
        if Path::new(include).is_absolute() {
            return Err(format!("include outside source tree: {include}"));
        }
        let key = match include {
            "../rwkernel_argument.h" | "../rwkernel_slot.h" | "../sql.h" => include[3..].to_owned(),
            _ => {
                let mut parts = Vec::new();
                for part in directory.split('/').chain(include.split('/')) {
                    match part {
                        "" | "." => (),
                        ".." => {
                            parts.pop().ok_or_else(|| format!("include outside source tree: {include}"))?;
                        }
                        name => parts.push(name),
                    }
                }
                parts.join("/")
            }
        };
        if files.contains_key(&key) {
            continue;
        }
        let file = path.with_file_name(include);
        let header = load(&file).map_err(|error| format!("{}: {error}", file.display()))?;
        files.insert(key.clone(), header.clone());
        collect_headers(load, &file, &header, key.rsplit_once('/').map_or("", |(dir, _)| dir), files)?;
    }
    Ok(())
}

struct SourceFiles {
    language: &'static str,
    files: BTreeMap<String, String>,
    digest: [u8; 32],
}

pub fn source_digest(path: &Path, source: &str) -> Result<[u8; 32], String> {
    let (_, files) = implementation_sources(path, source, &|file| std::fs::read_to_string(file))?;
    Ok(files.digest)
}

fn implementation_sources(
    path: &Path,
    source: &str,
    load: &impl Fn(&Path) -> std::io::Result<String>,
) -> Result<(RwkernelDecl, SourceFiles), String> {
    use sha2::{Digest, Sha256};
    let declaration = machine_declaration(path, source)?;
    let extension =
        path.extension().and_then(|extension| extension.to_str()).ok_or("1:4: missing source extension")?;
    let architecture = declaration.architecture.as_str();
    let cpu = architecture_scopes(architecture).any(|scope| scope == "cpu");
    let (language, compatible) = match extension {
        "c" => ("c", cpu || architecture == "wasm32"),
        "cu" => {
            ("cuda", architecture == "gpu" || architecture_scopes(architecture).any(|scope| scope == "gpu/nvidia"))
        }
        "rs" => ("rust", cpu),
        _ => return Err("1:4: expected a .c, .cu or .rs implementation".into()),
    };
    if !compatible {
        return Err(format!(
            "1:4: {}: unsupported {language} implementation on {architecture}",
            declaration.sig.name
        ));
    }
    let mut headers = BTreeMap::new();
    if language == "c" {
        collect_headers(load, path, source, "", &mut headers)?;
    }
    let mut digest = Sha256::new();
    digest.update((source.len() as u64).to_le_bytes());
    digest.update(source);
    for (path, text) in &headers {
        for part in [path, text] {
            digest.update((part.len() as u64).to_le_bytes());
            digest.update(part);
        }
    }
    let filename = &declaration.sig.name.rsplit('/').next().unwrap()[1..];
    let main = format!("{filename}.{extension}");
    if headers.insert(main.clone(), source.to_owned()).is_some() {
        return Err(format!("header conflicts with main source: {main}"));
    }
    Ok((declaration, SourceFiles { language, files: headers, digest: digest.finalize().into() }))
}

pub fn register_rwkernel(kv: &mut Kv, path: &Path, compiler: &str, source: &str, host: bool) -> Result<(), String> {
    register_rwkernels(kv, [(path, compiler, source, host)])
}

pub fn register_rwkernels<'a>(
    kv: &mut Kv,
    sources: impl IntoIterator<Item = (&'a Path, &'a str, &'a str, bool)>,
) -> Result<(), String> {
    register_with_headers(kv, sources, |file| std::fs::read_to_string(file))
}

pub fn register_with_headers<'a>(
    kv: &mut Kv,
    sources: impl IntoIterator<Item = (&'a Path, &'a str, &'a str, bool)>,
    load: impl Fn(&Path) -> std::io::Result<String>,
) -> Result<(), String> {
    for (_, declaration, implementation) in checked_implementations(Some(kv), sources, load)? {
        register_implementation(kv, &declaration, implementation)?;
    }
    Ok(())
}

fn checked_implementations<'a>(
    store: Option<&Kv>,
    sources: impl IntoIterator<Item = (&'a Path, &'a str, &'a str, bool)>,
    load: impl Fn(&Path) -> std::io::Result<String>,
) -> Result<Vec<(&'a Path, RwkernelDecl, Implementation<'a>)>, String> {
    let mut batch = Vec::new();
    for (path, compiler, source, host) in sources {
        let (declaration, files) =
            implementation_sources(path, source, &load).map_err(|error| format!("{}:{error}", path.display()))?;
        let implementation = prepare_implementation(files, compiler, source, host)
            .map_err(|error| format!("{}: {error}", path.display()))?;
        batch.push((path, declaration, implementation));
    }
    let mut implementations = Implementations::default();
    for (path, declaration, implementation) in &batch {
        implementations
            .add(declaration, implementation.language, store)
            .map_err(|error| format!("{}:1:4: {error}", path.display()))?;
    }
    let names = implementations.signatures.keys().map(|name| (keytree::lib_symbol(name), kvkind::KIND_DEF_RWKERNEL));
    check_library_names(store, names)?;
    Ok(batch)
}

pub struct CpuBinding<'a> {
    pub path: &'a Path,
    pub signature: FuncSig,
    pub target: &'static str,
    pub digest: [u8; 32],
}

pub fn cpu_bindings<'a>(
    architecture: &str,
    sources: &[(&str, &'a Path, String)],
) -> Result<Vec<CpuBinding<'a>>, String> {
    parser::check_architecture(architecture).map_err(|error| format!("{architecture}: {error}"))?;
    let batch = checked_implementations(
        None,
        sources.iter().map(|(_, path, source)| (*path, "clang", source.as_str(), false)),
        |file| std::fs::read_to_string(file),
    )?;
    let mut candidates = BTreeMap::new();
    for ((relative, path, _), (_, declaration, implementation)) in sources.iter().zip(batch) {
        let name = declaration.sig.name.clone();
        if relative.strip_suffix(".c") != Some(name.as_str()) {
            return Err(format!("{}:1:4: expected {name}.c, got {relative}", path.display()));
        }
        if declaration.architecture.split('/').next() != architecture.split('/').next() {
            continue;
        }
        candidates.entry(name).or_insert_with(HashMap::new).insert(
            declaration.architecture,
            CpuBinding {
                path,
                signature: declaration.sig,
                target: implementation.target,
                digest: implementation.digest,
            },
        );
    }
    candidates
        .into_iter()
        .map(|(name, mut alternatives)| {
            architecture_scopes(architecture)
                .find_map(|scope| alternatives.remove(scope))
                .ok_or_else(|| format!("{name}: no C implementation for {architecture}"))
        })
        .collect()
}

fn machine_declaration(path: &Path, source: &str) -> Result<RwkernelDecl, String> {
    let header = source
        .lines()
        .next()
        .and_then(|line| line.strip_prefix("// "))
        .filter(|line| line.starts_with("def "))
        .ok_or("1:1: expected // def on the first line")?;
    if source.split_once('\n').is_none_or(|(_, body)| body.trim().is_empty()) {
        return Err("2:1: missing rwkernel implementation".into());
    }
    let decl = parser::parse_rwkernel_declaration(header)
        .map_err(|error| format!("1:{}: {}", error.pos.col + 3, error.message))?;
    let name = decl.sig.name.as_str();
    let leaf = name.rsplit('/').next().unwrap();
    let filename = &leaf[1..];
    if filename.is_empty()
        || !matches!(path.file_stem().and_then(|v| v.to_str()), Some(stem) if stem == leaf || stem == filename)
    {
        return Err(format!("1:4: file name must match {name}"));
    }
    Ok(decl)
}

fn source_file_count(kv: &Kv, directory: &str) -> usize {
    kv.list(directory, false, false)
        .into_iter()
        .map(|child| if child.ends_with('/') { source_file_count(kv, &format!("{directory}{child}")) } else { 1 })
        .sum()
}

struct Implementation<'a> {
    language: &'static str,
    compiler: &'a str,
    target: &'static str,
    files: BTreeMap<String, String>,
    digest: [u8; 32],
}

fn prepare_implementation<'a>(
    SourceFiles { language, files, digest }: SourceFiles,
    compiler: &'a str,
    source: &str,
    host: bool,
) -> Result<Implementation<'a>, String> {
    if !matches!((language, compiler), ("c", "clang" | "gcc") | ("rust", "rustc") | ("cuda", "nvcc")) {
        return Err(format!("invalid source language {language} for compiler {compiler}"));
    }
    let host = host || source.lines().any(|line|
        local_header(line) == Some("kvlang_runtime.h") || line.trim() == "#include <document.h>"
    );
    let slot = files.contains_key("rwkernel_slot.h")
        || source.lines().any(|line| line.trim() == "#include <rwkernel_slot.h>");
    let target = if host {
        "host"
    } else if slot {
        "slot"
    } else {
        "compute"
    };
    Ok(Implementation { language, compiler, target, files, digest })
}

fn register_implementation(kv: &mut Kv, decl: &RwkernelDecl, implementation: Implementation) -> Result<(), String> {
    let Implementation { language, compiler, target, files, digest } = implementation;
    let name = decl.sig.name.as_str();
    let architecture = decl.architecture.as_str();
    declare_rwkernel(kv, &decl.sig, true)?;
    let implementations = format!("/lib/{name}/.implementation");
    kv.mkindex(&format!("{implementations}/"))?;
    for scope in architecture_scopes(architecture) {
        kv.mkindex(&format!("{implementations}/{scope}/"))?;
    }
    let base = format!("{implementations}/{architecture}/{language}");
    let sources = format!("/lib/{name}/.src/{architecture}/{language}/");
    kv.mkindex(&format!("{base}/"))?;
    let target_key = format!("{base}/target");
    let mut fields = vec![(format!("{base}/compiler"), compiler)];
    fields.extend(files.iter().map(|(path, text)| (format!("{sources}{path}"), text.as_str())));
    let key = format!("{base}/‥ctime");
    let previous = kv.get_one(&target_key);
    let published = !kv.get_one(&key).is_empty();
    if published
        && ffi::attribute(&previous, SOURCE_DIGEST) == Some(&digest)
        && matches_cell(&previous, "[]char/utf8", target.as_bytes())
        && fields.iter().all(|(path, text)| matches_cell(&kv.get_one(path), "[]char/utf8", text.as_bytes()))
        && source_file_count(kv, &sources) == files.len()
    {
        return Ok(());
    }
    let ctime = next_ctime(kv, &key)?;
    let selector = format!("/lib/{name}/.isa");
    let selected = kv.get_one(&selector);
    if !selected.is_empty() {
        let target =
            std::str::from_utf8(kvkind::body(&selected)).map_err(|_| format!("{selector}: invalid architecture"))?;
        let owner = architecture_scopes(target)
            .find(|scope| *scope == architecture || implementation_languages(kv, name, scope).next().is_some());
        if owner == Some(architecture) {
            kv.del(&selector)?;
        }
    }
    if published {
        kv.del(&key)?;
    }
    kv.del_tree(&sources)?;
    let mut attributes = ffi::langtype_attributes("[]char/utf8");
    attributes.push(SOURCE_DIGEST);
    attributes.extend_from_slice(&(digest.len() as u16).to_le_bytes());
    attributes.extend_from_slice(&digest);
    kv.set_with_attributes(&target_key, target.as_bytes(), &attributes)?;
    for (path, text) in fields {
        ffi::new_char_byte(kv, &path, text.as_bytes(), "[]char/utf8")?;
    }
    ffi::new_int64(kv, &key, ctime, "int64")
}
