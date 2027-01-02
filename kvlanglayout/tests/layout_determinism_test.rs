pub mod support;

use kvlanglayout::Kv;
use std::collections::BTreeMap;
use std::process::Command;
use support::TempDirectory;

fn layout_in_process(run: usize) -> BTreeMap<String, Vec<u8>> {
    let directory = TempDirectory::new(&format!("layout_determinism_{run}"));
    let source = directory.join("input.kv");
    std::fs::write(&source, "def probe(*int64 #x) -> (*int64 #y) {\n    z:int64 = *x + 1\n    *y = vendor/_future(z)\n}\n").unwrap();
    {
        let mut library = Kv::conn(&directory.dsn());
        kvlanglayout::init_dirs(&mut library).unwrap();
        support::declare(&mut library, "def vendor/_future(int64) -> (int64)");
    }
    let status = Command::new(env!("CARGO_BIN_EXE_kvlanglayout"))
        .arg(source)
        .arg(directory.dsn())
        .status()
        .unwrap();
    assert!(status.success());
    let library = Kv::conn(&directory.dsn());
    let prefix = "/lib/probe/.text/";
    let slots: BTreeMap<_, _> = library.list(prefix, false, false).into_iter()
        .filter(|name| name.starts_with("@[2]int32:"))
        .map(|name| {
            let value = library.get_one(&format!("{prefix}{name}"));
            (name, value)
        }).collect();
    assert!(slots.contains_key("@[2]int32:2,0"));
    slots
}

#[test]
fn layout_is_deterministic_across_processes() {
    let expected = layout_in_process(0);
    for run in 1..16 {
        assert_eq!(layout_in_process(run), expected);
    }
}

#[test]
fn command_reports_only_initializers_from_this_source() {
    let directory = TempDirectory::new("layout_initializers");
    let source = directory.join("input.kv");
    let run = |code: &str| {
        std::fs::write(&source, code).unwrap();
        let output = Command::new(env!("CARGO_BIN_EXE_kvlanglayout"))
            .arg(&source)
            .arg(directory.dsn())
            .output()
            .unwrap();
        assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
        String::from_utf8(output.stdout).unwrap()
    };
    assert_eq!(run("lib a/ {\nx:int64 = 1\n}\ny:int64 = 2\n"), "ENTRY=a/init\ninit\n");
    assert_eq!(run("lib a/ {\ndef foo() -> () {\nreturn\n}\n}\n"), "ENTRY=\n");
}
