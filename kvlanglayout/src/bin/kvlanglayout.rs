use std::env;
use std::fs;
use std::path::Path;

use kvlanglayout::{compile, format, init_dirs, printlib, standard_library, vet, vet_with_store, Kv};

fn read_src(path: &str) -> String {
    fs::read_to_string(path).unwrap_or_else(|e| die(&format!("read {path}: {e}")))
}

fn require_dsn(arg: Option<&str>) -> String {
    match arg {
        Some(v) if !v.is_empty() => v.to_string(),
        _ => {
            eprintln!("缺少 DSN：kvlanglayout 只接受 shm://，且必须显式给出（无默认值）。");
            eprintln!("例：kvlanglayout hello.kv shm:///tmp/kv.shm");
            eprintln!("    kvlanglayout printlib hello.kv /lib shm:///tmp/kv.shm");
            std::process::exit(2);
        }
    }
}

fn die(msg: &str) -> ! {
    eprintln!("{msg}");
    std::process::exit(1);
}

fn open_store(dsn: &str) -> Kv {
    let mut kv = Kv::try_conn(dsn).unwrap_or_else(|e| die(&e));
    if let Err(e) = init_dirs(&mut kv) {
        die(&format!("init_dirs {dsn}: {e}"));
    }
    kv
}

fn language_source(directory: &Path, module: &str) -> Option<String> {
    let files = fs::read_dir(directory).unwrap_or_else(|error| die(&format!("{}: {error}", directory.display())));
    for entry in files {
        let path = entry.unwrap_or_else(|error| die(&error.to_string())).path();
        if path.is_dir() {
            if let Some(source) = language_source(&path, module) { return Some(source); }
        } else if path.extension().is_some_and(|extension| extension == "kv") {
            let source = read_src(path.to_str().unwrap());
            let target = standard_library::module(&source)
                .unwrap_or_else(|error| die(&format!("{}: {error}", path.display())));
            if target == module { return Some(source); }
        }
    }
    None
}

fn layout_source(kv: &mut Kv, path: &Path, source: &str, languages: Option<&str>) -> Result<Vec<String>, String> {
    let absolute = std::path::absolute(path).map_err(|error| error.to_string())?;
    let root = absolute.ancestors().find(|parent| parent.ends_with("stdlib") && parent.join("English/English.kv").is_file());
    if let Some(root) = root {
        let relative = absolute.strip_prefix(root).unwrap();
        let directory = relative.components().next().unwrap().as_os_str();
        let entrance = root.join(directory).join(directory).with_extension("kv");
        if entrance.is_file() && standard_library::module(&read_src(entrance.to_str().unwrap()))?.is_empty() {
            if languages.is_some() { return Err("a language file already names one language".into()); }
            return standard_library::compile(kv, None, &[source]);
        }
        let module = relative.parent().unwrap().to_str().unwrap();
        let english = root.join("English").join(if module.is_empty() { "English" } else { module }).with_extension("kv");
        if english.is_file() {
            let sources = languages.unwrap_or(standard_library::DEFAULT_LANGUAGE).split(',').map(|language| {
                if !kvlanglayout::scanner::is_identifier(language) { return Err("invalid language name".to_owned()); }
                if language == standard_library::DEFAULT_LANGUAGE { return Ok(read_src(english.to_str().unwrap())); }
                language_source(&root.join(language), module).ok_or_else(|| format!("{language}: missing translation for {}", relative.display()))
            }).collect::<Result<Vec<_>, _>>()?;
            return standard_library::compile(kv, Some(source), &sources);
        }
    }
    if languages.is_some() { return Err("--language requires a numbered standard library module".into()); }
    compile(kv, source)
}

fn layout_or_die(filename: &str, dsn: &str, languages: Option<&str>) -> (Kv, Vec<String>) {
    let mut kv = open_store(dsn);
    let source = read_src(filename);
    let initializers = layout_source(&mut kv, Path::new(filename), &source, languages)
        .unwrap_or_else(|error| die(&format!("layout failed: {error}")));
    (kv, initializers)
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if (3..=4).contains(&args.len()) && args[1] == "vet" {
        let src = read_src(&args[2]);
        let result = match args.get(3) {
            Some(dsn) => {
                let mut kv = Kv::conn(dsn);
                vet_with_store(&mut kv, &src)
            }
            None => vet(&src),
        };
        match result {
            Ok(()) => println!("ok"),
            Err(e) => {
                eprintln!("{e}");
                std::process::exit(1);
            }
        }
        return;
    }
    if args.len() == 3 && args[1] == "format" {
        let src = read_src(&args[2]);
        match format(&src) {
            Ok(s) => print!("{s}"),
            Err(e) => {
                eprintln!("format 失败: {e}");
                std::process::exit(1);
            }
        }
        return;
    }
    if (4..=5).contains(&args.len()) && args[1] == "printlib" {
        let prefix = if args.len() == 5 { &args[3] } else { "/lib" };
        let dsn = require_dsn(args.last().map(String::as_str));
        let (mut kv, _) = layout_or_die(&args[2], &dsn, None);
        print!("{}", printlib(&mut kv, prefix));
        return;
    }
    if !(2..=4).contains(&args.len()) {
        eprintln!("usage: kvlanglayout <file.kv> <connection> [--language=English,中文]\n       kvlanglayout vet <file.kv> [connection]\n       kvlanglayout format <file.kv>\n       kvlanglayout printlib <file.kv> [prefix] <connection>");
        std::process::exit(1);
    }
    let dsn = require_dsn(args.get(2).map(String::as_str));
    let languages = args.get(3).map(|option| option.strip_prefix("--language=").unwrap_or_else(|| die("expected --language=<names>")));
    let (_, initializers) = layout_or_die(&args[1], &dsn, languages);
    println!("ENTRY={}", initializers.join("\n"));
    eprintln!("[kvlanglayout] {} -> {}", args[1], dsn);
}
