mod function;
mod program;

use kvlanglayout::{ffi, kvkind, Kv};
use std::{cell::RefCell, path::Path};

const DOCUMENT: &str = "/lib/browser/document/";
const STATE: &str = "/lib/browser/state/";
const STEP: &str = "/lib/browser/event/step";

const SOURCES: &[(&str, &str)] = include!(concat!(env!("OUT_DIR"), "/document.rs"));

struct Browser {
    library: Kv,
    response: Vec<u8>,
}

thread_local! {
    static BROWSER: RefCell<Browser> = RefCell::new(Browser {
        library: Kv::conn("browser"), response: Vec::new()
    });
}

fn compile(library: &mut Kv, source: &str) -> Result<Vec<u8>, String> {
    kvlanglayout::init_dirs(library)?;
    library.mkindex(DOCUMENT)?;
    library.mkindex(STATE)?;
    rwkernellayout::register_rwkernels(
        library,
        SOURCES.iter().map(|(path, text)| (Path::new(path), "clang", *text, false)),
    )?;
    kvlanglayout::code::compile_with(library, source, |file| {
        if !file.types.is_empty()
            || !file.structs.is_empty()
            || !file.init_body.is_empty()
            || !file.top_level_calls.is_empty()
            || file.funcs.iter().any(|function| function.pkg != "page")
        {
            return Err("expected only functions in lib page/ with def mount() on wasm32".into());
        }
        Ok(())
    })?;
    program::compile(library)
}

#[no_mangle]
pub fn reserve(length: usize) -> *mut u8 {
    BROWSER.with_borrow_mut(|browser| {
        browser.response.resize(length, 0);
        browser.response.as_mut_ptr()
    })
}

#[no_mangle]
pub fn build() -> bool {
    BROWSER.with_borrow_mut(|Browser { library, response }| {
        let source = std::str::from_utf8(response).unwrap();
        match compile(library, source) {
            Ok(program) => {
                *response = program;
                true
            }
            Err(error) => {
                *response = error.into_bytes();
                false
            }
        }
    })
}

#[no_mangle]
pub fn result() -> *const u8 {
    BROWSER.with_borrow(|browser| browser.response.as_ptr())
}

#[no_mangle]
pub fn length() -> usize {
    BROWSER.with_borrow(|browser| browser.response.len())
}

fn tree(library: &Kv, path: &str, rows: &mut Vec<serde_json::Value>) {
    let wire = library.get_one(path);
    let kind = ffi::wire_langtype(&wire).unwrap_or_default();
    let body = ffi::xh_body_slice(&wire);
    let value = match kind.as_str() {
        "" => String::new(),
        kvkind::KIND_DEF_LANGTYPE => kvkind::display(&wire, &kind).split_once(':').unwrap().1.to_owned(),
        "[]char/utf8" => String::from_utf8_lossy(body).into_owned(),
        "rwfunc" | "rwkernel" | "def rwkernel" if body.is_empty() => String::new(),
        _ => kvkind::plain(&wire, &kind),
    };
    rows.push(serde_json::json!({"path":path,"langtype":kind,"bytes":body.len(),"value":value}));
    if path.ends_with('/') {
        for name in library.list(path, false, false) {
            tree(library, &format!("{path}{name}"), rows);
        }
    }
}

#[no_mangle]
pub fn inspect(all: bool) {
    BROWSER.with_borrow_mut(|browser| {
        let mut rows = Vec::new();
        if all {
            tree(&browser.library, "/", &mut rows);
        } else {
            tree(&browser.library, STATE, &mut rows);
            tree(&browser.library, STEP, &mut rows);
            tree(&browser.library, "/vthread/", &mut rows);
        }
        browser.response = serde_json::to_vec(&rows).unwrap();
    })
}
