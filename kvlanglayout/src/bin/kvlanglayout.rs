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
        let src = read_src(&args[2]);
        let (mut kv, _) = layout_or_die(&src, &dsn);
        print!("{}", printlib(&mut kv, prefix));
        return;
    }
    if !(2..=3).contains(&args.len()) {
        eprintln!("usage: kvlanglayout <file.kv> <connection>\n       kvlanglayout vet <file.kv> [connection]\n       kvlanglayout format <file.kv>\n       kvlanglayout printlib <file.kv> [prefix] <connection>");
        std::process::exit(1);
    }
    let dsn = require_dsn(args.get(2).map(String::as_str));
    let src = read_src(&args[1]);

    let (_, initializers) = layout_or_die(&src, &dsn);
    println!("ENTRY={}", initializers.join("\n"));
    eprintln!("[kvlanglayout] {} -> {}", args[1], dsn);
}
