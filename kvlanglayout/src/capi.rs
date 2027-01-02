
use std::ffi::CStr;
use std::fs;
use std::os::raw::{c_char, c_int};
use std::panic::catch_unwind;

use crate::{compile, format, init_dirs, kvkind, printlib, printstack, vet, Kv};

fn cstr<'a>(p: *const c_char) -> &'a str {
    if p.is_null() {
        return "";
    }
    unsafe { CStr::from_ptr(p).to_str().unwrap_or("") }
}

fn write_out(buf: *mut c_char, cap: u32, s: &str) {
    if buf.is_null() || cap == 0 {
        return;
    }
    let b = s.as_bytes();
    let n = b.len().min(cap as usize - 1);
    unsafe {
        std::ptr::copy_nonoverlapping(b.as_ptr(), buf as *mut u8, n);
        *buf.add(n) = 0;
    }
}

fn layout_core(src: &str, dsn: &str) -> Result<String, String> {
    let mut kv = Kv::conn(dsn);
    init_dirs(&mut kv)?;
    Ok(compile(&mut kv, src)?.join("\n"))
}

fn finish(
    r: std::thread::Result<Result<String, String>>,
    entry_out: *mut c_char,
    entry_cap: u32,
    err_out: *mut c_char,
    err_cap: u32,
) -> i32 {
    match r {
        Ok(Ok(entry)) => {
            write_out(entry_out, entry_cap, &entry);
            0
        }
        Ok(Err(e)) => {
            write_out(err_out, err_cap, &e);
            -1
        }
        Err(_) => {
            write_out(err_out, err_cap, "layout panicked (invalid program)");
            -1
        }
    }
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutOpenLibrary(connection: *const c_char, space: &mut crate::ffi::Handle) -> Option<Box<Kv>> {
    let library = Kv::try_conn(cstr(connection)).ok()?;
    *space = library.handle();
    Some(Box::new(library))
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutSpace(library: &Kv) -> crate::ffi::Handle {
    library.handle()
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutCloseLibrary(library: Box<Kv>) {
    drop(library);
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutPublishDefinition(
    library: &mut Kv,
    name: *const c_char,
    source: *const c_char,
    error: *mut c_char,
    capacity: u32,
) -> i32 {
    let result = catch_unwind(std::panic::AssertUnwindSafe(|| {
        crate::code::publish_definition(library, cstr(name), cstr(source))?;
        Ok(String::new())
    }));
    finish(result, std::ptr::null_mut(), 0, error, capacity)
}

type SourceVisitor = extern "C" fn(*mut std::ffi::c_void, u32, i32, *const u8, usize, *const u8, usize, u64, i32, i32, *const u8, usize);

fn visit_definition(
    library: &Kv,
    name: *const c_char,
    source: Option<(*const u8, usize)>,
    context: *mut std::ffi::c_void,
    emit: SourceVisitor,
    error: *mut c_char,
    capacity: u32,
) -> i32 {
    use crate::code::Cell;
    let result = catch_unwind(|| {
        let collect = |row, column, cell: Cell<'_>| {
            let mut position = crate::scanner::Pos::default();
            let mut characters = std::borrow::Cow::Borrowed(&[][..]);
            let (name, kind, bits) = match cell {
                Cell::Call(function, name, _, _, flags, start) => {
                    position = start;
                    (name, "", u64::from(function) | u64::from(flags))
                }
                Cell::Slot(name, kind, flags) => (name, kind, flags.into()),
                Cell::Characters(text, element, kind) => {
                    characters = crate::ffi::character_bytes(element, text);
                    ("", kind, 0)
                }
                Cell::Literal(kind, bytes) => {
                    let bits = match (kind, bytes) {
                        ("bool", [value]) => *value as u64,
                        ("float32", bytes) if bytes.len() == 4 => u32::from_le_bytes(bytes.try_into().unwrap()) as u64,
                        ("int64" | "float64", bytes) if bytes.len() == 8 => u64::from_le_bytes(bytes.try_into().unwrap()),
                        _ => {
                            characters = std::borrow::Cow::Borrowed(bytes);
                            0
                        }
                    };
                    ("", kind, bits)
                }
            };
            emit(context, row, column, name.as_ptr(), name.len(), kind.as_ptr(), kind.len(), bits,
                 position.line, position.col, characters.as_ptr(), characters.len());
            Ok(())
        };
        match source {
            Some((address, length)) => {
                let bytes = unsafe { std::slice::from_raw_parts(address, length) };
                let text = std::str::from_utf8(bytes).map_err(|message| message.to_string())?;
                crate::code::visit_source(library, cstr(name), text, collect)
            }
            None => crate::code::visit_function(library, cstr(name), collect),
        }
    });
    match result {
        Ok(Ok(loop_candidate)) => i32::from(loop_candidate),
        Ok(Err(message)) => finish(Ok(Err(message)), std::ptr::null_mut(), 0, error, capacity),
        Err(panic) => finish(Err(panic), std::ptr::null_mut(), 0, error, capacity),
    }
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutVisitSource(
    library: &Kv,
    name: *const c_char,
    source: *const u8,
    length: usize,
    context: *mut std::ffi::c_void,
    emit: SourceVisitor,
    error: *mut c_char,
    capacity: u32,
) -> i32 {
    visit_definition(library, name, Some((source, length)), context, emit, error, capacity)
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutVisitFunction(
    library: &Kv,
    name: *const c_char,
    context: *mut std::ffi::c_void,
    emit: SourceVisitor,
    error: *mut c_char,
    capacity: u32,
) -> i32 {
    visit_definition(library, name, None, context, emit, error, capacity)
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutFile(
    path: *const c_char,
    dsn: *const c_char,
    entry_out: *mut c_char,
    entry_cap: u32,
    err_out: *mut c_char,
    err_cap: u32,
) -> i32 {
    let (path, dsn) = (cstr(path).to_string(), cstr(dsn).to_string());
    let r = catch_unwind(|| {
        let src = fs::read_to_string(&path).map_err(|e| format!("read {path}: {e}"))?;
        layout_core(&src, &dsn)
    });
    finish(r, entry_out, entry_cap, err_out, err_cap)
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutCode(
    src: *const c_char,
    dsn: *const c_char,
    entry_out: *mut c_char,
    entry_cap: u32,
    err_out: *mut c_char,
    err_cap: u32,
) -> i32 {
    let (src, dsn) = (cstr(src).to_string(), cstr(dsn).to_string());
    let r = catch_unwind(|| layout_core(&src, &dsn));
    finish(r, entry_out, entry_cap, err_out, err_cap)
}

#[cfg(not(target_arch = "wasm32"))]
#[no_mangle]
pub(crate) unsafe extern "C" fn kvlangLayoutIntoLibrary(
    library: &mut Kv,
    path: *const u8,
    length: usize,
    source: *const c_char,
    entry: *mut c_char,
    entry_capacity: u32,
    error: *mut c_char,
    capacity: u32,
) -> i32 {
    let result = catch_unwind(std::panic::AssertUnwindSafe(|| {
        let root = crate::ffi::binary_path(&crate::keytree::lib_symbol(""))?;
        if path.is_null() || length != root.len() || unsafe { std::slice::from_raw_parts(path, length) } != root {
            return Err("expected /lib/".into());
        }
        Ok(compile(library, cstr(source))?.join("\n"))
    }));
    finish(result, entry, entry_capacity, error, capacity)
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutVet(src: *const c_char, err_out: *mut c_char, err_cap: u32) -> i32 {
    let src = cstr(src).to_string();
    match catch_unwind(|| vet(&src)) {
        Ok(Ok(())) => 0,
        Ok(Err(e)) => {
            write_out(err_out, err_cap, &e);
            -1
        }
        Err(_) => {
            write_out(err_out, err_cap, "vet panicked (invalid program)");
            -1
        }
    }
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutFormat(
    src: *const c_char,
    out: *mut c_char,
    out_cap: u32,
    err_out: *mut c_char,
    err_cap: u32,
) -> i32 {
    let src = cstr(src).to_string();
    match catch_unwind(|| format(&src)) {
        Ok(Ok(s)) => {
            write_out(out, out_cap, &s);
            0
        }
        Ok(Err(e)) => {
            write_out(err_out, err_cap, &e);
            -1
        }
        Err(_) => {
            write_out(err_out, err_cap, "format panicked (invalid program)");
            -1
        }
    }
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutPrintlib(
    lib: *const c_char,
    dsn: *const c_char,
    out: *mut c_char,
    out_cap: u32,
    err_out: *mut c_char,
    err_cap: u32,
) -> i32 {
    let lib = cstr(lib).to_string();
    let dsn = cstr(dsn).to_string();
    let r = catch_unwind(|| -> Result<String, String> {
        let mut kv = Kv::conn(&dsn);
        Ok(printlib(&mut kv, &lib))
    });
    match r {
        Ok(Ok(s)) => {
            write_out(out, out_cap, &s);
            0
        }
        Ok(Err(e)) => {
            write_out(err_out, err_cap, &e);
            -1
        }
        Err(_) => {
            write_out(err_out, err_cap, "printlib panicked");
            -1
        }
    }
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutPrintstack(
    vid: u64,
    dsn: *const c_char,
    out: *mut c_char,
    out_cap: u32,
    err_out: *mut c_char,
    err_cap: u32,
) -> i32 {
    let dsn = cstr(dsn).to_string();
    let r = catch_unwind(|| -> Result<String, String> {
        let mut kv = Kv::conn(&dsn);
        Ok(printstack(&mut kv, vid))
    });
    match r {
        Ok(Ok(s)) => {
            write_out(out, out_cap, &s);
            0
        }
        Ok(Err(e)) => {
            write_out(err_out, err_cap, &e);
            -1
        }
        Err(_) => {
            write_out(err_out, err_cap, "printstack panicked");
            -1
        }
    }
}


#[repr(C)]
pub struct kvlangKindexpr {
    pub ref_: i32,
    pub ndim: i32,
    pub dims: [i32; 8],
    pub array_len: i32,
    pub kind: [u8; 64],
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub unsafe extern "C" fn kvlangKindexprParse(
    langtype: *const c_char,
    out: *mut kvlangKindexpr,
) -> i32 {
    if langtype.is_null() || out.is_null() {
        return -1;
    }
    let s = cstr(langtype);
    match catch_unwind(|| parse_kindexpr(s)) {
        Ok(Some(v)) => {
            unsafe { out.write(v) };
            0
        }
        _ => -1,
    }
}

fn parse_kindexpr(s: &str) -> Option<kvlangKindexpr> {
    let (ref_, body) = match s.as_bytes().first()? {
        b'*' => (1, &s[1..]),
        b'@' => (2, &s[1..]),
        _ => (0, s),
    };
    if body.is_empty() {
        return None;
    }
    let (dims, kind) = kvkind::parse_langtype(body);
    let mut out = kvlangKindexpr {
        ref_,
        ndim: 0,
        dims: [0; 8],
        array_len: 1,
        kind: [0; 64],
    };
    if dims.len() > out.dims.len() {
        return None;
    }
    out.ndim = dims.len() as i32;
    for (i, &d) in dims.iter().enumerate() {
        if d < 0 {
            return None;
        }
        out.dims[i] = d;
        out.array_len = out.array_len.checked_mul(d)?;
    }
    let kb = kind.as_bytes();
    if kb.len() >= out.kind.len() {
        return None;
    }
    out.kind[..kb.len()].copy_from_slice(kb);
    Some(out)
}

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutDefineRwkernel(
    dsn: *const c_char,
    opcode: *const c_char,
    read_langtypes: *const *const c_char,
    read_count: u32,
    write_langtypes: *const *const c_char,
    write_count: u32,
    read_flags: *const u8,
    write_flags: *const u8,
    variadic: c_int,
    err_out: *mut c_char,
    err_cap: u32,
) -> c_int {
    let dsn = cstr(dsn).to_string();
    let opcode = cstr(opcode).to_string();
    let (reads, writes) = match (
        collect_langtypes(read_langtypes, read_count),
        collect_langtypes(write_langtypes, write_count),
    ) {
        (Some(r), Some(w)) => (r, w),
        (None, _) => {
            write_out(
                err_out,
                err_cap,
                "define rwkernel: read_count > 0 but read_langtypes is NULL",
            );
            return -1;
        }
        (_, None) => {
            write_out(
                err_out,
                err_cap,
                "define rwkernel: write_count > 0 but write_langtypes is NULL",
            );
            return -1;
        }
    };
    let r = catch_unwind(|| {
        let reads = parameters(reads, read_flags, true)?;
        let writes = parameters(writes, write_flags, false)?;
        define_rwkernel_core(&dsn, &opcode, reads, writes, variadic != 0)
    });
    match r {
        Ok(Ok(())) => 0,
        Ok(Err(e)) => {
            write_out(err_out, err_cap, &e);
            -1
        }
        Err(_) => {
            write_out(err_out, err_cap, "define rwkernel panicked (invalid input)");
            -1
        }
    }
}

fn collect_langtypes(ptr: *const *const c_char, count: u32) -> Option<Vec<String>> {
    if count == 0 {
        return Some(Vec::new());
    }
    if ptr.is_null() {
        return None;
    }
    Some(
        (0..count as usize)
            .map(|i| cstr(unsafe { *ptr.add(i) }).to_string())
            .collect(),
    )
}

fn define_rwkernel_core(
    dsn: &str,
    opcode: &str,
    mut params: Vec<crate::ast::Param>,
    returns: Vec<crate::ast::Param>,
    variadic: bool,
) -> Result<(), String> {
    if opcode.is_empty() {
        return Err("define rwkernel: opcode is empty".to_string());
    }
    if opcode.split('/').any(|part| matches!(part, "" | "." | "..") || part.contains('\u{b7}')) {
        return Err(format!("define rwkernel {opcode}: expected a relative path"));
    }
    if variadic {
        let last = params.last_mut().ok_or("variadic requires at least one read parameter")?;
        last.ty.push_str("...");
    }
    let signature = crate::ast::FuncSig { name: opcode.to_string(), params, returns };
    let mut kv = Kv::conn(dsn);
    init_dirs(&mut kv)?;
    let key = crate::keytree::lib_symbol(opcode);
    crate::code::check_library_names(Some(&mut kv), [(key, crate::kvkind::KIND_DEF_RWKERNEL)])?;
    crate::code::write_rwkernel_decl(&mut kv, &signature)
}

fn parameters(types: Vec<String>, flags: *const u8, reading: bool) -> Result<Vec<crate::ast::Param>, String> {
    let common = kvkind::OPTIONAL | kvkind::REQUIRED_READ;
    let allowed = if reading { common } else { common | kvkind::READ_WRITE | kvkind::CONDITIONAL_WRITE };
    types.into_iter().enumerate().map(|(index, ty)| {
        let flags = if flags.is_null() { 0 } else { unsafe { *flags.add(index) } };
        if flags & !allowed != 0 || (!reading && flags & kvkind::REQUIRED_READ != 0 && flags & kvkind::READ_WRITE == 0)
            || !crate::langtype::valid_parameter_target(&ty) {
            return Err(format!("invalid parameter {}: {ty}, flags {flags}", index + 1));
        }
        Ok(crate::ast::Param {
            scope: crate::ast::PathScope::Value,
            name: String::new(),
            ty,
            by_ref: String::new(),
            optional: flags & crate::kvkind::OPTIONAL != 0,
            effect: crate::effects::Effect::decode(flags),
        })
    }).collect()
}

type TypeParent = unsafe extern "C" fn(*const std::ffi::c_void, *const u8, usize, *mut *const u8) -> usize;

fn type_parent(context: *const std::ffi::c_void, parent: TypeParent) -> impl FnMut(&str) -> Option<String> {
    move |name| unsafe {
        let mut data = std::ptr::null();
        let length = parent(context, name.as_ptr(), name.len(), &mut data);
        if length == 0 { return None; }
        std::str::from_utf8(std::slice::from_raw_parts(data, length)).ok().map(str::to_owned)
    }
}

#[no_mangle]
pub unsafe extern "C" fn kvlangLayoutValueSize(
    context: *const std::ffi::c_void, parent: TypeParent, actual: *const u8, length: usize,
    bits: &mut u64, bytes: &mut u32,
) -> c_int {
    if actual.is_null() { return 0; }
    let Ok(value) = std::str::from_utf8(std::slice::from_raw_parts(actual, length)) else { return 0; };
    let Some(size) = crate::langtype::value_size(value, type_parent(context, parent)) else { return 0; };
    (*bits, *bytes) = size;
    1
}

#[no_mangle]
pub unsafe extern "C" fn kvlangLayoutCanReinterpret(
    context: *const std::ffi::c_void, parent: TypeParent,
    source: *const u8, source_length: usize, target: *const u8, target_length: usize,
    body: *const u8, body_length: u32,
) -> c_int {
    if source.is_null() || target.is_null() || body.is_null() { return 0; }
    let text = |data, length| std::str::from_utf8(std::slice::from_raw_parts(data, length));
    let (Ok(source), Ok(target)) = (text(source, source_length), text(target, target_length)) else { return 0 };
    let bytes = std::slice::from_raw_parts(body, body_length as usize);
    c_int::from(crate::langtype::can_reinterpret(source, target, type_parent(context, parent), Some(bytes)))
}

#[no_mangle]
pub unsafe extern "C" fn kvlangLayoutAcceptsRead(
    context: *const std::ffi::c_void,
    parent: TypeParent,
    declared: *const u8, declared_length: usize, actual: *const u8, actual_length: usize,
    inline_bytes: *const u64,
) -> c_int {
    use crate::langtype::{read_constraint, ReadConstraint};
    if declared.is_null() || actual.is_null() {
        return 0;
    }
    let text = |data, length| std::str::from_utf8(std::slice::from_raw_parts(data, length));
    let (Ok(target), Ok(value)) = (text(declared, declared_length), text(actual, actual_length)) else {
        return 0;
    };
    match read_constraint(target, value, type_parent(context, parent)) {
        Some(ReadConstraint::Proven) => 1,
        Some(ReadConstraint::BodyLength(bytes)) => c_int::from(inline_bytes.as_ref() == Some(&bytes)),
        _ => 0,
    }
}

type ParentVisitor = extern "C" fn(*mut std::ffi::c_void, *const u8, usize, *const u8, usize) -> bool;

#[cfg_attr(not(target_arch = "wasm32"), no_mangle)]
pub extern "C" fn kvlangLayoutReadConstraint(
    library: &Kv, declared: *const c_char, actual: *const c_char, required: &mut u64,
    context: *mut std::ffi::c_void, visit: ParentVisitor,
) -> c_int {
    use crate::langtype::{read_constraint, ReadConstraint};
    let parent = |name: &str| {
        let value = crate::code::stored_parent(Some(library), name)?;
        visit(context, name.as_ptr(), name.len(), value.as_ptr(), value.len()).then_some(value)
    };
    match read_constraint(cstr(declared), cstr(actual), parent) {
        Some(ReadConstraint::Proven) => 0,
        Some(ReadConstraint::BodyLength(bytes)) => { *required = bytes; 1 }
        Some(ReadConstraint::PackedBits(bits)) => { *required = bits; 2 }
        None => -1,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parse(s: &str) -> Option<kvlangKindexpr> {
        let c = std::ffi::CString::new(s).unwrap();
        let mut out = kvlangKindexpr {
            ref_: -9,
            ndim: -9,
            dims: [-9; 8],
            array_len: -9,
            kind: [0xff; 64],
        };
        let rc = unsafe { kvlangKindexprParse(c.as_ptr(), &mut out) };
        (rc == 0).then_some(out)
    }

    fn kind(k: &kvlangKindexpr) -> &str {
        let n = k.kind.iter().position(|&b| b == 0).unwrap();
        std::str::from_utf8(&k.kind[..n]).unwrap()
    }

    #[test]
    fn foreign_signatures_require_typed_targets() {
        for target in ["", "*int64", "int64|*float64", "()", "int64|"] {
            assert!(parameters(vec![target.into()], std::ptr::null(), true).is_err(), "{target}");
        }
        assert!(parameters(vec!["int64|float64".into()], std::ptr::null(), true).is_ok());
    }

    #[test]
    fn kindexpr_parse_contract() {
        let k = parse("[2,3]int64").unwrap();
        assert_eq!(
            (k.ref_, k.ndim, &k.dims[..2], k.array_len, kind(&k)),
            (0, 2, &[2, 3][..], 6, "int64")
        );
        let k = parse("*[4]float32").unwrap();
        assert_eq!(
            (k.ref_, k.ndim, k.array_len, kind(&k)),
            (1, 1, 4, "float32")
        );
        let k = parse("@char/utf8").unwrap();
        assert_eq!(
            (k.ref_, k.ndim, k.array_len, kind(&k)),
            (2, 0, 1, "char/utf8")
        );
        assert!(parse("[1,1,1,1,1,1,1,1,1]int64").is_none());
        assert!(parse("[65536,65536]int64").is_none());
        assert!(parse("[-1]int64").is_none());
        assert!(parse(&format!("/lib/{}", "x".repeat(70))).is_none());
        assert!(parse("").is_none() && parse("*").is_none());
        let rc = unsafe { kvlangKindexprParse(std::ptr::null(), std::ptr::null_mut()) };
        assert_eq!(rc, -1);
    }
}
