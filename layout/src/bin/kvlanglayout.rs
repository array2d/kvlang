
use std::env;
use std::fs;

use kvlanglayout::{compile, format, init_dirs, printlib, vet, vet_with_store, Kv};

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

fn layout_or_die(src: &str, dsn: &str) -> (Kv, Vec<String>) {
    let mut kv = open_store(dsn);
    let initializers = compile(&mut kv, src).unwrap_or_else(|error| die(&format!("layout failed: {error}")));
    (kv, initializers)
}

fn parameter_types(parameters: &[kvlanglayout::ast::Param]) -> String {
    parameters.iter().map(|parameter| parameter.ty.as_str()).collect::<Vec<_>>().join(" ")
}

fn hex_digest(digest: [u8; 32]) -> String {
    digest.iter().map(|byte| format!("{byte:02x}")).collect()
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.get(1).is_some_and(|action| action == "rwkernel") {
        if args.get(2).is_some_and(|action| action == "--digest") {
            for path in &args[3..] {
                let (_, digest) = kvlanglayout::code::implementation_sources(Some(path.as_ref()), &read_src(path))
                    .unwrap_or_else(|error| die(&format!("{path}: {error}")));
                println!("{}", hex_digest(digest));
            }
            return;
        }
        if args.get(2).is_some_and(|action| action == "--select-c") {
            if args.len() < 6 || args.len() % 2 != 0 {
                die("usage: kvlanglayout rwkernel --select-c <architecture> <relative-path> <source> ...");
            }
            let sources = args[4..].chunks_exact(2).map(|pair| {
                (pair[0].as_str(), std::path::Path::new(&pair[1]), read_src(&pair[1]))
            }).collect::<Vec<_>>();
            let bindings = kvlanglayout::code::cpu_bindings(&args[3], &sources).unwrap_or_else(|error| die(&error));
            for binding in bindings {
                let signature = binding.signature;
                println!("{}\t{}\t{}\t{}\t{}\t{}", signature.name, binding.target,
                    parameter_types(&signature.params), parameter_types(&signature.returns),
                    hex_digest(binding.digest), binding.path.display());
            }
            return;
        }
        let host = args.get(4).is_some_and(|value| value == "--host");
        let first = 4 + usize::from(host);
        if args.len() <= first {
            die("usage: kvlanglayout rwkernel <dsn> <clang|gcc|rustc|nvcc> [--host] <source>...");
        }
        let mut kv = open_store(&args[2]);
        let sources = args[first..].iter().map(|path| (std::path::Path::new(path), read_src(path)))
            .collect::<Vec<_>>();
        let batch = sources.iter().map(|(path, source)| (*path, args[3].as_str(), source.as_str(), host));
        kvlanglayout::code::register_rwkernels(&mut kv, batch).unwrap_or_else(|error| die(&error));
        return;
    }
    if args.len() >= 3 && args[1] == "vet" {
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
    if args.len() >= 3 && args[1] == "format" {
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
    if args.len() >= 3 && args[1] == "printlib" {
        let prefix = args.get(3).map(String::as_str).unwrap_or("/lib");
        let dsn = require_dsn(args.get(4).map(String::as_str));
        let src = read_src(&args[2]);
        let (mut kv, _) = layout_or_die(&src, &dsn);
        print!("{}", printlib(&mut kv, prefix));
        return;
    }
    if args.len() < 2 {
        eprintln!("usage: kvlanglayout <file.kv> [dsn]  |  kvlanglayout {{vet|format}} <file.kv>  |  kvlanglayout printlib <file.kv> [prefix] [dsn]");
        std::process::exit(1);
    }
    let dsn = require_dsn(args.get(2).map(String::as_str));
    let src = read_src(&args[1]);

    let (_, initializers) = layout_or_die(&src, &dsn);
    println!("ENTRY={}", initializers.join("\n"));
    eprintln!("[rust-layout] {} -> {}", args[1], dsn);
}
