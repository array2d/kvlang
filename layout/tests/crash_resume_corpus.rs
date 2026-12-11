//! Tally of `‥crash_resume` states over `tutorial/` and `runtimec/tests/kv/` (ignored by default).
//!
//! cargo test --release --test crash_resume_corpus -- --ignored --nocapture [corpus-dir=<dir>] [verbose]
//! Each file gets its own `shm://<dir>/<n>/store.shm` (default dir:
//! `<repo>/workspace/tmp/crash-resume-corpus`). `verbose` lists every function.
//! `println`/`print`/`cerr` are declared first, as `runtimec/tests/kv_runner.c` does.

use kvlanglayout::{compile, init_dirs, kvkind, Kv};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

const CAPABILITIES: &str = "rwir _println(*[]char/utf32 #s...)\n\
                            rwir _print(*[]char/utf32 #s...)\n\
                            rwir _cerr(*[]char/utf32 #s...)\n";

const STORE_FILES: &[&str] = &[
    "store.shm",
    "store.shm.garb",
    "store.shm.gen",
    "store.shm.sbo.data",
    "store.shm.sbo.head",
];

fn kv_files(root: &Path, out: &mut Vec<PathBuf>) {
    let Ok(entries) = std::fs::read_dir(root) else {
        return;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_dir() {
            kv_files(&path, out);
        } else if path.extension().is_some_and(|e| e == "kv") {
            out.push(path);
        }
    }
}

/// (function dir, record) for every laid-out function under `prefix` (walk as `printlib` does:
/// `<base>/` directories and `<base>·` member containers).
fn records(kv: &mut Kv, prefix: &str, out: &mut Vec<(String, String)>) {
    for child in kv.list(prefix, false, true) {
        let base = child.trim_end_matches('/');
        if base.is_empty() || base.contains("\u{2025}") {
            continue;
        }
        let wire = kv.get_one(&format!("{prefix}{base}/\u{2025}crash_resume"));
        if !wire.is_empty() {
            out.push((format!("{prefix}{base}"), kvkind::value_string(&wire)));
            continue;
        }
        for sub in [format!("{prefix}{base}/"), format!("{prefix}{base}\u{b7}")] {
            if !kv.list(&sub, false, true).is_empty() {
                records(kv, &sub, out);
            }
        }
    }
}

#[test]
#[ignore = "corpus tally; run explicitly"]
fn crash_resume_corpus_tally() {
    let repo = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .unwrap()
        .to_path_buf();
    // 两个参数都走测试 argv，不走环境变量：环境变量是隐式输入，不进命令行也不进日志（G12）。
    //
    // **不带前导 `--`**：libtest 会拒绝 `--` 之后以 `-` 开头的参数（实测
    // `error: Unrecognized option: 'corpus-dir'`），位置参数才透传。约定写成：
    //
    //     cargo test --release --test crash_resume_corpus -- \
    //         --ignored --nocapture corpus-dir=/tmp/x verbose
    let arg = |name: &str| {
        let prefix = format!("{name}=");
        std::env::args().find_map(|a| a.strip_prefix(&prefix).map(str::to_string))
    };
    let work = arg("corpus-dir")
        .map(PathBuf::from)
        .unwrap_or_else(|| repo.join("workspace/tmp/crash-resume-corpus"));
    let verbose = std::env::args().any(|a| a == "verbose");
    let mut files = Vec::new();
    kv_files(&repo.join("tutorial"), &mut files);
    kv_files(&repo.join("runtimec/tests/kv"), &mut files);
    files.sort();
    let mut states: BTreeMap<String, usize> = BTreeMap::new();
    let mut reasons: BTreeMap<String, usize> = BTreeMap::new();
    let (mut failed, mut functions) = (0usize, 0usize);
    for (index, file) in files.iter().enumerate() {
        let relative = file.strip_prefix(&repo).unwrap().display().to_string();
        let dir = work.join(index.to_string());
        let _ = std::fs::create_dir_all(&dir);
        let src = std::fs::read_to_string(file).unwrap();
        {
            let mut kv = Kv::conn(&format!("shm://{}/store.shm", dir.display()));
            init_dirs(&mut kv).unwrap();
            compile(&mut kv, CAPABILITIES).unwrap();
            match compile(&mut kv, &src) {
                Err(e) => {
                    failed += 1;
                    if verbose {
                        println!("FAILED {relative}: {}", e.lines().next().unwrap_or(""));
                    }
                }
                Ok(_) => {
                    let mut found = Vec::new();
                    records(&mut kv, "/lib/", &mut found);
                    for (key, record) in found {
                        functions += 1;
                        let mut parts = record.splitn(3, ':');
                        let state = parts.next().unwrap_or("").to_string();
                        if state == "NOT_RESUMABLE" {
                            let reason = parts.nth(1).unwrap_or("");
                            let kind = if reason.starts_with('/') {
                                "<absolute key>"
                            } else {
                                reason
                            };
                            let kind = kind.split(':').next().unwrap_or(kind);
                            *reasons.entry(kind.to_string()).or_default() += 1;
                        }
                        *states.entry(state).or_default() += 1;
                        if verbose {
                            println!("{relative} {key} {record}");
                        }
                    }
                }
            }
        }
        for name in STORE_FILES {
            let _ = std::fs::remove_file(dir.join(name));
        }
        let _ = std::fs::remove_dir(&dir);
    }
    println!(
        "files={} layout_failed={failed} functions={functions}",
        files.len()
    );
    for (state, count) in &states {
        println!("{state} {count}");
    }
    for (reason, count) in &reasons {
        println!("  NOT reason {reason} {count}");
    }
    assert!(functions > 0, "no function laid out");
}
