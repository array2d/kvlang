
pub mod http;
pub mod json;
pub mod kvlanglayout;
pub mod math;
pub mod networld;
pub mod term;

use crate::engine::{Engine, KvResult};
use crate::ffi::*;
use std::collections::HashMap;
use std::ffi::CString;
use std::os::raw::c_char;
use std::sync::OnceLock;

pub type Handler = fn(&Engine, &str, &str) -> KvResult;

pub struct Rwkernel {
    pub rp: &'static [&'static str],
    pub wp: &'static [&'static str],
    pub run: Handler,
}

const fn rw(rp: &'static [&'static str], wp: &'static [&'static str], run: Handler) -> Rwkernel {
    Rwkernel { rp, wp, run }
}

const STR: &str = "*[]char/utf8|*[]char/utf32";
const UTF32: &str = "*[]char/utf32";
const TEXT: &[&str] = &[UTF32];
const NUM1: &[&str] = &["*float64|*int64"];
const NUM2: &[&str] = &["*float64|*int64", "*float64|*int64"];
const F64: &[&str] = &["*float64"];
const BOOL: &[&str] = &["*bool"];
const I64: &[&str] = &["*int64"];

pub const MYRWKERNELCAPS: &[(&str, Rwkernel)] = &[
    ("_input", rw(&[""], &["*"], |e, _, pc| term::input(e, pc))),
    ("_print", rw(&["*..."], &[], |e, _, pc| term::print_line(e, pc))),
    ("_println", rw(&["*..."], &[], |e, _, pc| term::print_line(e, pc))),
    ("_cerr", rw(&["*..."], &[], |e, _, pc| term::print_line(e, pc))),
    ("_printf", rw(&[STR, "*..."], &[], |e, _, pc| term::printf(e, pc))),
    ("json/_to", rw(&["*"], &["*"], |e, _, pc| json::to(e, pc))),
    ("json/_from", rw(&[""], &["*"], |e, _, pc| json::from(e, pc))),
    (
        "http/_call",
        rw(&[UTF32, UTF32, UTF32, UTF32], TEXT, |e, _, pc| http::call(e, pc)),
    ),
    ("kvlang/_vet", rw(TEXT, TEXT, |e, _, pc| text_rwkernel(e, pc, kvlanglayout::vet))),
    ("kvlang/_format", rw(TEXT, TEXT, |e, _, pc| text_rwkernel(e, pc, kvlanglayout::format))),
    ("kvlang/_layout", rw(TEXT, TEXT, |e, _, pc| text_rwkernel(e, pc, kvlanglayout::layout))),
    ("kvlang/_printlib", rw(TEXT, TEXT, |e, _, pc| text_rwkernel(e, pc, kvlanglayout::printlib))),
    (
        "kvlang/_printstack",
        rw(TEXT, TEXT, |e, _, pc| {
            let out = kvlanglayout::printstack(e, pc, &e.read0(pc));
            e.set_kv(&e.write0(pc), &out)
        }),
    ),
    (
        "networld/proc/_exec",
        rw(
            &["*'[int64]'[]char/utf32", "*'[int64]'[]char/utf32"],
            &["*uint8", "*[]uint8", "*[]uint8"],
            |e, _, pc| networld::proc::exec(e, pc),
        ),
    ),
    ("networld/fs/_size", rw(&[STR], I64, |e, _, pc| networld::fs::size(e, pc))),
    (
        "networld/fs/_read",
        rw(&[STR, "*int64", "*int64"], &["*[]uint8"], |e, _, pc| networld::fs::read(e, pc)),
    ),
    ("networld/fs/_write", rw(&[STR, "*[]uint8"], I64, |e, _, pc| networld::fs::write(e, pc))),
    ("networld/fs/_rename", rw(&[STR, STR], I64, |e, _, pc| networld::fs::rename(e, pc))),
    ("networld/fs/_isutf8", rw(&[STR], BOOL, |e, _, pc| networld::fs::isutf8(e, pc))),
    ("networld/fs/_append", rw(&[STR, "*[]uint8"], I64, |e, _, pc| networld::fs::append(e, pc))),
    (
        "networld/fs/_list",
        rw(&[STR], &["*'[int64]'[]char/utf32"], |e, _, pc| networld::fs::list(e, pc)),
    ),
    ("networld/fs/_del", rw(&[STR], I64, |e, _, pc| networld::fs::del(e, pc))),
    ("networld/fs/_mkdir", rw(&[STR], I64, |e, _, pc| networld::fs::mkdir(e, pc))),
    ("networld/fs/_exists", rw(&[STR], BOOL, |e, _, pc| networld::fs::exists(e, pc))),
    ("math/_sin", rw(NUM1, F64, math::dispatch)),
    ("math/_cos", rw(NUM1, F64, math::dispatch)),
    ("math/_tan", rw(NUM1, F64, math::dispatch)),
    ("math/_asin", rw(NUM1, F64, math::dispatch)),
    ("math/_acos", rw(NUM1, F64, math::dispatch)),
    ("math/_atan", rw(NUM1, F64, math::dispatch)),
    ("math/_atan2", rw(NUM2, F64, math::dispatch)),
    ("math/_sinh", rw(NUM1, F64, math::dispatch)),
    ("math/_cosh", rw(NUM1, F64, math::dispatch)),
    ("math/_tanh", rw(NUM1, F64, math::dispatch)),
    ("math/_floor", rw(NUM1, F64, math::dispatch)),
    ("math/_ceil", rw(NUM1, F64, math::dispatch)),
    ("math/_round", rw(NUM1, F64, math::dispatch)),
    ("math/_trunc", rw(NUM1, F64, math::dispatch)),
    ("math/_log2", rw(NUM1, F64, math::dispatch)),
    ("math/_log10", rw(NUM1, F64, math::dispatch)),
    ("math/_hypot", rw(NUM2, F64, math::dispatch)),
    ("math/_isnan", rw(NUM1, BOOL, math::dispatch)),
    ("math/_isinf", rw(NUM1, BOOL, math::dispatch)),
    ("math/_isfinite", rw(NUM1, BOOL, math::dispatch)),
];

fn text_rwkernel(eng: &Engine, pc: &str, f: fn(&Engine, &str) -> String) -> KvResult {
    let out = f(eng, &eng.read0(pc));
    eng.set_kv(&eng.write0(pc), &out)
}

static RWKERNELMAP: OnceLock<HashMap<&'static str, &'static Rwkernel>> = OnceLock::new();
pub fn rwkernelmap() -> &'static HashMap<&'static str, &'static Rwkernel> {
    RWKERNELMAP.get_or_init(|| MYRWKERNELCAPS.iter().map(|(name, instruction)| (*name, instruction)).collect())
}

pub fn register(eng: &Engine) {
    for (op, r) in MYRWKERNELCAPS {
        let rp: Vec<CString> = r.rp.iter().map(|s| cs(s)).collect();
        let wp: Vec<CString> = r.wp.iter().map(|s| cs(s)).collect();
        let rpp: Vec<*const c_char> = rp.iter().map(|c| c.as_ptr()).collect();
        let wpp: Vec<*const c_char> = wp.iter().map(|c| c.as_ptr()).collect();
        unsafe {
            kvlangDefRwkernel(
                eng.kv,
                cs(op).as_ptr(),
                rpp.as_ptr(),
                rpp.len() as i32,
                wpp.as_ptr(),
                wpp.len() as i32,
            )
        };
    }
}

pub fn is_inproc(op: &str) -> bool {
    rwkernelmap().contains_key(op)
}

pub fn in_myrwkernelcaps(op: &str) -> bool {
    is_inproc(op)
}

pub fn dispatch(eng: &Engine, op: &str, pc: &str) -> KvResult {
    match rwkernelmap().get(op) {
        Some(instruction) => (instruction.run)(eng, op, pc),
        None => Err(format!("unknown rwkernel: {op} @ {pc}")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn table_ops_match_previous_set() {
        const PREVIOUS: &[&str] = &[
            "_input", "_print", "_println", "_cerr", "_printf", "json/_to", "json/_from", "http/_call",
            "kvlang/_vet", "kvlang/_format", "kvlang/_layout", "kvlang/_printlib", "kvlang/_printstack",
            "networld/proc/_exec", "networld/fs/_size", "networld/fs/_read", "networld/fs/_write",
            "networld/fs/_rename", "networld/fs/_isutf8", "networld/fs/_append", "networld/fs/_list",
            "networld/fs/_del", "networld/fs/_mkdir", "networld/fs/_exists", "math/_sin", "math/_cos",
            "math/_tan", "math/_asin", "math/_acos", "math/_atan", "math/_atan2", "math/_sinh",
            "math/_cosh", "math/_tanh", "math/_floor", "math/_ceil", "math/_round", "math/_trunc",
            "math/_log2", "math/_log10", "math/_hypot", "math/_isnan", "math/_isinf", "math/_isfinite",
        ];
        let ops: Vec<&str> = MYRWKERNELCAPS.iter().map(|(op, _)| *op).collect();
        assert_eq!(ops, PREVIOUS, "registration order / op set changed");
        assert_eq!(rwkernelmap().len(), MYRWKERNELCAPS.len(), "duplicate opcode in MYRWKERNELCAPS");
        for op in PREVIOUS {
            assert!(is_inproc(op) && in_myrwkernelcaps(op), "{op}");
        }
        for op in ["", "vthread/run", "numpy/add", "math/exp"] {
            assert!(!is_inproc(op) && !in_myrwkernelcaps(op), "{op}");
        }
        let eng = Engine {
            rt: std::ptr::null_mut(),
            kv: std::ptr::null_mut(),
            dsn: String::new(),
            ext: None,
        };
        assert!(dispatch(&eng, "numpy/add", "/vthread/1/[0]/[0,0]").is_err());
    }

    #[test]
    fn embedded_stdlib_all_vet() {
        let dsn = format!("shm:///tmp/kvlang-stdlib-vet-{}", std::process::id());
        let kv = unsafe { kvspaceConnect(cs(&dsn).as_ptr()) };
        assert!(!kv.is_null());
        let eng = Engine {
            rt: std::ptr::null_mut(),
            kv,
            dsn,
            ext: None,
        };
        for (name, src) in crate::stdlib::EMBEDDED_KV {
            assert_eq!(
                kvlanglayout::vet(&eng, src),
                "ok",
                "stdlib/{name} failed vet"
            );
        }
    }
}
