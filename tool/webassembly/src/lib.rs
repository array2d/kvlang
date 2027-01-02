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

const FUNCTIONS: &[(&str, &str)] = include!(concat!(env!("OUT_DIR"), "/functions.rs"));
extern "C" {
    fn initialize_library(entry: *const u8) -> i32;
}

fn interpret(library: &mut Kv, source: &str) -> Result<Vec<u8>, String> {
    rwkernellayout::register_with_headers(
        library,
        FUNCTIONS.iter().map(|(path, text)| (Path::new(path), "clang", *text, false)),
        |path| match path.file_name().and_then(|name| name.to_str()) {
            Some("rwkernel_argument.h") => Ok(include_str!("../../../rwkernel/rwkernel_argument.h").to_owned()),
            Some("rwkernel_slot.h") => Ok(include_str!("../../../rwkernel/rwkernel_slot.h").to_owned()),
            _ => Err(std::io::ErrorKind::NotFound.into()),
        },
    )?;
    let (modules, main): (Vec<Vec<String>>, String) = serde_json::from_str(source).map_err(|error| error.to_string())?;
    for module in modules {
        let (source, languages) = module.split_first().ok_or("empty module")?;
        let initializers = if languages.is_empty() {
            kvlanglayout::compile(library, source)?
        } else {
            kvlanglayout::standard_library::compile(library, Some(source), languages)?
        };
        for entry in initializers {
            let name = std::ffi::CString::new(entry.as_str()).unwrap();
            let status = unsafe { initialize_library(name.as_ptr().cast()) };
            if status != 1 {
                return Err(format!("initializer {entry} failed ({status})"));
            }
        }
    }
    let entries = kvlanglayout::code::compile_with(library, &main, |file| {
        if file.funcs.iter().any(|f| f.architecture != "cpu") {
            return Err("only CPU functions can run in the interpreter".into());
        }
        Ok(())
    })?;
    let entry = match entries.as_slice() {
        [] => "test",
        [one] => one,
        _ => return Err("one entry per vid is required".into()),
    };
    Ok(std::ffi::CString::new(entry).unwrap().into_bytes_with_nul())
}

fn compile(library: &mut Kv, source: &str, interpreted: bool, first: u64) -> Result<Vec<u8>, String> {
    kvlanglayout::init_dirs(library)?;
    ffi::xvalue_to_wire(library, "/vthread/‥nextvid", "uint64", &first.to_le_bytes())?;
    if interpreted {
        return interpret(library, source);
    }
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
pub extern "C" fn reserve(length: usize) -> *mut u8 {
    BROWSER.with_borrow_mut(|browser| {
        browser.response.resize(length, 0);
        browser.response.as_mut_ptr()
    })
}

fn respond(operation: impl FnOnce(&mut Kv, &str) -> Result<Vec<u8>, String>) -> bool {
    BROWSER.with_borrow_mut(|Browser { library, response }| {
        let source = std::str::from_utf8(response).unwrap();
        match operation(library, source) {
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
pub extern "C" fn language_module() -> bool {
    respond(|_, source| kvlanglayout::standard_library::module(source).map(String::into_bytes))
}

#[no_mangle]
pub extern "C" fn build(interpreted: bool, first: u64) -> bool {
    respond(|library, source| compile(library, source, interpreted, first))
}

#[no_mangle]
pub extern "C" fn result() -> *const u8 {
    BROWSER.with_borrow(|browser| browser.response.as_ptr())
}

#[no_mangle]
pub extern "C" fn length() -> usize {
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
        ty if ffi::langtype_is_pointer(ty) => kvkind::display(&wire, ty),
        ty if ty.starts_with('[') && !ty.contains("]char/") => {
            let formatted = kvkind::display(&wire, ty);
            formatted.strip_prefix(ty).and_then(|text| text.strip_prefix(':')).unwrap_or(&formatted).to_string()
        }
        "rwfunc" | "rwkernel" | "def rwkernel" if body.is_empty() => String::new(),
        _ => kvkind::plain(&wire, &kind),
    };
    let mut key = serde_json::json!({"path":path,"langtype":kind,"bytes":body.len(),"value":value});
    if !path.ends_with('/') && wire.len() <= 128 && body.len() <= 16 {
        use std::fmt::Write;
        let mut hexadecimal = String::with_capacity(wire.len() * 2);
        for byte in wire {
            write!(hexadecimal, "{byte:02x}").unwrap();
        }
        key["hexadecimal"] = hexadecimal.into();
    }
    rows.push(key);
    if path.ends_with('/') {
        for name in library.list(path, false, false) {
            tree(library, &format!("{path}{name}"), rows);
        }
    }
}

#[no_mangle]
pub extern "C" fn inspect(all: bool) {
    BROWSER.with_borrow_mut(|browser| {
        let mut rows = Vec::new();
        if all {
            tree(&browser.library, "/", &mut rows);
        } else {
            if !browser.library.get_one(STEP).is_empty() {
                tree(&browser.library, STATE, &mut rows);
                tree(&browser.library, STEP, &mut rows);
            }
            tree(&browser.library, "/vthread/", &mut rows);
        }
        browser.response = serde_json::to_vec(&rows).unwrap();
    })
}
