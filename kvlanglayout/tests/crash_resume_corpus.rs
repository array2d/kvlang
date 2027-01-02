pub mod support;

use kvlanglayout::{compile, init_dirs, kvkind, Kv};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

fn source_files(root: &Path, extension: &str) -> Vec<PathBuf> {
    let mut files = Vec::new();
    for entry in std::fs::read_dir(root).unwrap() {
        let path = entry.unwrap().path();
        if path.is_dir() {
            files.extend(source_files(&path, extension));
        } else if path.extension().is_some_and(|value| value == extension) {
            files.push(path);
        }
    }
    files.sort();
    files
}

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
        let sub = format!("{prefix}{base}/");
        if !kv.list(&sub, false, true).is_empty() {
            records(kv, &sub, out);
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
    let arg = |name: &str| {
        let prefix = format!("{name}=");
        std::env::args().find_map(|a| a.strip_prefix(&prefix).map(str::to_string))
    };
    let work = arg("corpus-dir")
        .map(PathBuf::from)
        .unwrap_or_else(|| repo.join("workspace/tmp/crash-resume-corpus"));
    let verbose = std::env::args().any(|a| a == "verbose");
    let files = source_files(&repo.join("tutorial/cpu"), "kv");
    let signatures: Vec<_> = source_files(&repo.join("rwkernel"), "c")
        .into_iter()
        .filter(|path| path.file_name().unwrap().as_encoded_bytes().starts_with(b"_"))
        .map(|path| support::rwkernel_signature(&path))
        .collect();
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
            for signature in &signatures {
                kvlanglayout::code::declare_rwkernel(&mut kv, signature, true).unwrap();
            }
            compile(&mut kv, include_str!("../../stdlib/stdio/print.kv")).unwrap();
            compile(&mut kv, include_str!("../../stdlib/print.kv")).unwrap();
            let mut dependencies = Vec::new();
            records(&mut kv, "/lib/", &mut dependencies);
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
                        if dependencies.iter().any(|(loaded, _)| *loaded == key) { continue; }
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
        kvlanglayout::ffi::remove_test_store(&format!("shm://{}/store.shm", dir.display()));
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
