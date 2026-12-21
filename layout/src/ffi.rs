const KVSPACE_TEXT_STRICT: i32 = 4;
const KVSPACE_KEY_BINARY: i32 = 1;
const KVSPACE_KEY_SEGMENTS: i32 = 2;

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct Segment {
    data: *const u8,
    length: u64,
    kind: i32,
    directory: u32,
}

#[repr(C)]
#[derive(Default)]
struct Listing {
    members: *mut Segment,
    member_capacity: u64,
    data: *mut u8,
    data_capacity: u64,
    count: u64,
    bytes: u64,
    maximum: u64,
    generation: u64,
}
use std::ffi::CString;
use std::os::raw::{c_char, c_int, c_void};


pub type Handle = *mut c_void;


extern "C" {
    fn kvspaceConnect(dsn: *const c_char) -> Handle;
    fn kvspaceClose(handle: Handle);
    fn kvspaceResolveOffset(
        handle: Handle,
        key: *const c_char, key_length: u64, key_anchor: *const std::ffi::c_void, key_format: i32,
        value_offset: *mut u64,
    ) -> c_int;
    fn kvspaceFree(handle: Handle, key: *const c_char, key_length: u64, key_anchor: *const std::ffi::c_void, key_format: i32) -> c_int;
    fn kvspaceXvalueInProcessAddress(handle: Handle) -> *mut u8;
    fn kvspaceListMembers(handle: Handle, key: *const u8, length: u64, anchor: *const c_void, format: i32, listing: *mut Listing) -> c_int;
    fn kvspaceKeyToText(key: *const u8, length: u64, anchor: *const c_void, format: i32, output_format: i32, text: *mut u8, capacity: u64, used: *mut u64) -> c_int;
    fn kvspaceKeyEncode(key: *const u8, length: u64, anchor: *const c_void, format: i32, data: *mut u8, capacity: u64, used: *mut u64) -> c_int;
    fn kvspaceDeleteTree(handle: Handle, key: *const c_char, key_length: u64, key_anchor: *const std::ffi::c_void, key_format: i32) -> c_int;
    fn kvspaceMakeIndex(handle: Handle, key: *const c_char, key_length: u64, key_anchor: *const std::ffi::c_void, key_format: i32) -> c_int;
    fn kvlangXvalueNewT(
        handle: *mut c_void,
        key: *const c_char,
        raw: *const u8,
        raw_len: u32,
        langtype: *const c_char,
    ) -> *mut u8;
    fn kvlangXvalueNewBufferArray(
        handle: *mut c_void,
        key: *const c_char,
        data: *const u8,
        data_len: u64,
        langtype: *const c_char,
    ) -> *mut u8;
    fn kvlangXvalueNewCompactArray(
        handle: *mut c_void,
        key: *const c_char,
        dims: *const u64,
        ndim: u32,
        raw: *const u8,
        raw_len: u64,
        langtype: *const c_char,
    ) -> *mut u8;
    fn kvlangXvalueNewCode(
        handle: *mut c_void,
        key: *const c_char,
        body: *const u8,
        body_len: u64,
        langtype: *const c_char,
    ) -> *mut u8;
    fn kvlangXvalueNewChar(
        handle: *mut c_void,
        key: *const c_char,
        bytes: *const u8,
        len: u32,
        langtype: *const c_char,
    ) -> *mut u8;
    fn kvlangXvalueNewBool(
        handle: *mut c_void,
        key: *const c_char,
        v: u8,
        langtype: *const c_char,
    ) -> *mut u8;
    fn kvlangXvalueNewInt64(
        handle: *mut c_void,
        key: *const c_char,
        v: i64,
        langtype: *const c_char,
    ) -> *mut u8;
    fn kvlangXvalueNewFloat64(
        handle: *mut c_void,
        key: *const c_char,
        v: f64,
        langtype: *const c_char,
    ) -> *mut u8;
}


pub const PREFIX: usize = 16;

const OFF_ATTRSLEN: usize = 8;
const OFF_PADDING: usize = 10;

#[inline]
pub fn xh_len(data: &[u8]) -> u64 {
    match data.get(0..8) {
        Some(b) => u64::from_le_bytes([b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]]),
        None => 0,
    }
}
#[inline]
pub fn xh_attrs_len(data: &[u8]) -> u16 {
    match data.get(OFF_ATTRSLEN..OFF_ATTRSLEN + 2) {
        Some(b) => u16::from_le_bytes([b[0], b[1]]),
        None => 0,
    }
}
#[inline]
pub fn xh_padding(data: &[u8]) -> Option<&[u8]> {
    data.get(OFF_PADDING..PREFIX)
}
#[inline]
pub fn binary_path(path: &str) -> Result<Vec<u8>, String> {
    let mut length = 0;
    let encode = |data: *mut u8, capacity, used: &mut u64| unsafe {
        kvspaceKeyEncode(path.as_ptr(), path.len() as u64, std::ptr::null(), KVSPACE_TEXT_STRICT, data, capacity, used)
    };
    if encode(std::ptr::null_mut(), 0, &mut length) != 0 || length == 0 {
        return Err(format!("invalid pointer path {path}"));
    }
    let mut bytes = vec![0; length as usize];
    storage_status("encode", path, encode(bytes.as_mut_ptr(), length, &mut length))?;
    Ok(bytes)
}

fn path_text(data: *const u8, length: u64, format: i32) -> String {
    let mut used = 0;
    let render = |text: *mut u8, capacity, used: &mut u64| unsafe {
        kvspaceKeyToText(data, length, std::ptr::null(), format, KVSPACE_TEXT_STRICT, text, capacity, used)
    };
    assert_eq!(render(std::ptr::null_mut(), 0, &mut used), 0);
    let mut bytes = vec![0; used as usize + 1];
    assert_eq!(render(bytes.as_mut_ptr(), used + 1, &mut used), 0);
    bytes.truncate(used as usize);
    String::from_utf8(bytes).unwrap()
}

pub fn pointer_text(data: &[u8]) -> String {
    if data.is_empty() { return String::new(); }
    path_text(data.as_ptr(), data.len() as u64, KVSPACE_KEY_BINARY)
}

pub fn langtype_is_pointer(langtype: &str) -> bool {
    langtype.starts_with('*')
}
#[inline]
pub fn xh_is_none(data: &[u8]) -> bool {
    data.is_empty() || (data.len() >= PREFIX && xh_len(data) == 0)
}

pub fn xh_body_slice(data: &[u8]) -> &[u8] {
    let len = xh_len(data) as usize;
    let Some(end) = PREFIX.checked_add(len) else {
        return &[];
    };
    if end > data.len() {
        return &[];
    }
    &data[PREFIX..end]
}


fn storage_status(operation: &str, key: &str, status: c_int) -> Result<(), String> {
    if status == 0 {
        return Ok(());
    }
    let error = std::io::Error::from_raw_os_error(-status);
    Err(format!("kvspace {operation} {key:?}: {error}"))
}

fn call_ctor(
    what: &str,
    key: &str,
    f: impl FnOnce(*mut c_void, *const c_char) -> *mut u8,
) -> Result<(), String> {
    let ck = CString::new(key).expect("no NUL in key");
    let wire = f(std::ptr::null_mut(), ck.as_ptr());
    if wire.is_null() {
        return Err(format!("kvlangxvalue {what} failed for {key:?}"));
    }
    Ok(())
}


fn connect_or_panic(dsn: &str) -> Handle {
    let c = CString::new(dsn).expect("no NUL in dsn");
    let h = unsafe { kvspaceConnect(c.as_ptr()) };
    if h.is_null() {
        panic!("kvspace connect failed: {dsn}");
    }
    h
}

pub fn test_dsn(tag: &str) -> String {
    format!("shm:///tmp/kvlanglayout_{}_{}", tag, std::process::id())
}

pub fn remove_test_store(dsn: &str) {
    let path = dsn.trim_start_matches("shm://");
    for suffix in ["", ".garb", ".gen", ".sbo.data", ".sbo.head"] {
        let _ = std::fs::remove_file(format!("{path}{suffix}"));
    }
}

pub struct Kv {
    h: Handle,
}

impl Kv {
    pub fn conn(dsn: &str) -> Kv {
        Kv {
            h: connect_or_panic(dsn),
        }
    }

    pub fn handle(&self) -> Handle {
        self.h
    }

    pub fn try_conn(dsn: &str) -> Result<Kv, String> {
        let c = CString::new(dsn).map_err(|_| format!("dsn contains NUL: {dsn:?}"))?;
        let h = unsafe { kvspaceConnect(c.as_ptr()) };
        if h.is_null() {
            return Err(format!("kvspace connect failed: {dsn}"));
        }
        Ok(Kv { h })
    }

    pub fn del(&mut self, key: &str) -> Result<(), String> {
        let name = CString::new(key).expect("no NUL in key");
        let status = unsafe { kvspaceFree(self.h, name.as_ptr(), name.as_bytes().len() as u64, std::ptr::null(), KVSPACE_TEXT_STRICT) };
        if std::io::Error::from_raw_os_error(-status).kind() == std::io::ErrorKind::NotFound {
            return Ok(());
        }
        storage_status("free", key, status)
    }

    pub fn patch_body_u16(&mut self, key: &str, offset: usize, v: u16) -> Result<(), String> {
        let off = self.resolve_value_offset(key)?;
        let base = unsafe { kvspaceXvalueInProcessAddress(self.h) };
        if base.is_null() {
            return Err(format!("{key}: backend has no in-process address space"));
        }
        unsafe {
            let dst = base.add(off as usize + 16 + offset) as *mut u8;
            std::ptr::copy_nonoverlapping(v.to_le_bytes().as_ptr(), dst, 2);
        }
        Ok(())
    }

    pub fn get_one(&mut self, key: &str) -> Vec<u8> {
        let Ok(off) = self.resolve_value_offset(key) else {
            return Vec::new();
        };
        let base = unsafe { kvspaceXvalueInProcessAddress(self.h) };
        if base.is_null() {
            return Vec::new();
        }
        unsafe {
            let head = std::slice::from_raw_parts(base.add(off as usize), 16);
            let body_len = u64::from_le_bytes(head[0..8].try_into().unwrap()) as usize;
            let attrs_len = u16::from_le_bytes([head[8], head[9]]) as usize;
            let total = 16 + body_len + attrs_len;
            std::slice::from_raw_parts(base.add(off as usize), total).to_vec()
        }
    }

    pub fn langtype_of(&mut self, key: &str) -> String {
        let wire = self.get_one(key);
        wire_langtype(&wire).unwrap_or_default()
    }

    pub fn list(&mut self, prefix: &str, _expand_ext: bool, _resolve: bool) -> Vec<String> {
        let mut listing = Listing::default();
        let mut members: Vec<Segment> = Vec::new();
        let mut bytes = Vec::new();
        loop {
            let status = unsafe { kvspaceListMembers(self.h, prefix.as_ptr(), prefix.len() as u64,
                std::ptr::null(), KVSPACE_TEXT_STRICT, &mut listing) };
            if listing.count <= listing.member_capacity && listing.bytes <= listing.data_capacity {
                if status != 0 {
                    return Vec::new();
                }
                return members.iter().take(listing.count as usize).map(|member| {
                    let name = path_text(std::ptr::from_ref(member).cast(), 1, KVSPACE_KEY_SEGMENTS);
                    name[1..].to_owned()
                }).collect();
            }
            members.resize(listing.count as usize, Segment::default());
            bytes.resize(listing.bytes as usize, 0u8);
            listing.members = members.as_mut_ptr();
            listing.member_capacity = listing.count;
            listing.data = bytes.as_mut_ptr();
            listing.data_capacity = listing.bytes;
        }
    }

    pub fn del_tree(&mut self, prefix: &str) -> Result<(), String> {
        let name = CString::new(prefix).expect("no NUL in key");
        let status = unsafe { kvspaceDeleteTree(self.h, name.as_ptr(), name.as_bytes().len() as u64, std::ptr::null(), KVSPACE_TEXT_STRICT) };
        storage_status("deltree", prefix, status)
    }

    pub fn mkindex(&mut self, path: &str) -> Result<(), String> {
        let name = CString::new(path).expect("no NUL in key");
        let status = unsafe { kvspaceMakeIndex(self.h, name.as_ptr(), name.as_bytes().len() as u64, std::ptr::null(), KVSPACE_TEXT_STRICT) };
        storage_status("mkindex", path, status)
    }

    fn resolve_value_offset(&self, key: &str) -> Result<u64, String> {
        let name = CString::new(key).expect("no NUL in key");
        let mut value_offset = 0;
        let status = unsafe {
            kvspaceResolveOffset(self.h, name.as_ptr(), name.as_bytes().len() as u64, std::ptr::null(), KVSPACE_TEXT_STRICT, &mut value_offset)
        };
        storage_status("resolve", key, status)?;
        Ok(value_offset)
    }
}

impl Drop for Kv {
    fn drop(&mut self) {
        unsafe { kvspaceClose(self.h) };
    }
}


fn al_to_dims(kind: &str, array_len: i32) -> Vec<i32> {
    if kind.starts_with("char/") {
        vec![array_len.max(0)]
    } else if array_len > 1 {
        vec![array_len]
    } else {
        Vec::new()
    }
}

pub static EMPTY_CSTR: [u8; 1] = [0];

pub fn langtype_cstr(langtype: &str) -> CString {
    CString::new(langtype).unwrap_or_else(|_| CString::new("").unwrap())
}

pub fn with_langtype(wire: &[u8], langtype: &str) -> Vec<u8> {
    if wire.len() < PREFIX {
        return wire.to_vec();
    }
    let bodylen = xh_len(wire) as usize;
    let Some(body_end) = PREFIX.checked_add(bodylen) else {
        return wire.to_vec();
    };
    if body_end > wire.len() {
        return wire.to_vec();
    }
    let mut out = wire[..body_end].to_vec();
    let attr_len_pos = OFF_ATTRSLEN;
    out[OFF_PADDING..PREFIX].fill(0);
    if langtype.is_empty() {
        out[attr_len_pos..attr_len_pos + 2].copy_from_slice(&0u16.to_le_bytes());
        return out;
    }
    let l = langtype.len();
    if l > usize::from(u16::MAX) - 3 {
        return wire.to_vec();
    }
    let mut attr = Vec::with_capacity(3 + l);
    attr.push(1u8);
    attr.extend_from_slice(&(l as u16).to_le_bytes());
    attr.extend_from_slice(langtype.as_bytes());
    let alen = u16::try_from(attr.len()).expect("attr region fits u16");
    out[attr_len_pos..attr_len_pos + 2].copy_from_slice(&alen.to_le_bytes());
    out.extend_from_slice(&attr);
    out
}

pub fn xvalue_to_wire(
    kv: &mut Kv,
    key: &str,
    kind: &str,
    raw: &[u8],
    array_len: i32,
    langtype: &str,
) -> Result<(), String> {
    let dims = al_to_dims(kind, array_len);
    let h = kv.handle();
    let ck = CString::new(key).expect("no NUL in key");
    let lt = langtype_cstr(langtype);
    if kind == "char" || kind.starts_with("char/") {
        return call_ctor("NewBufferArray", key, |_, _| unsafe {
            kvlangXvalueNewBufferArray(
                h, ck.as_ptr(), raw.as_ptr(), raw.len() as u64, lt.as_ptr(),
            )
        });
    }
    if !dims.is_empty() && !kind.starts_with('\'') && !kind.starts_with('/') {
        let d: Vec<u64> = dims.iter().map(|&x| x as u64).collect();
        return call_ctor("NewCompactArray", key, |_, _| unsafe {
            kvlangXvalueNewCompactArray(
                h, ck.as_ptr(), d.as_ptr(), d.len() as u32,
                raw.as_ptr(), raw.len() as u64, lt.as_ptr(),
            )
        });
    }
    if kind == "rwkernel" || kind == "def langtype" || (kind == "rwfunc" && !raw.is_empty()) {
        return call_ctor("NewCode", key, |_, _| unsafe {
            kvlangXvalueNewCode(
                h, ck.as_ptr(), raw.as_ptr(), raw.len() as u64, lt.as_ptr(),
            )
        });
    }
    call_ctor("NewT", key, |_, _| unsafe {
        kvlangXvalueNewT(h, ck.as_ptr(), raw.as_ptr(), raw.len() as u32, lt.as_ptr())
    })
}

pub fn wire_langtype(wire: &[u8]) -> Option<String> {
    if wire.len() < PREFIX {
        return None;
    }
    if !xh_padding(wire).is_some_and(|p| p.iter().all(|&b| b == 0)) {
        return None;
    }
    let body_len = xh_len(wire) as usize;
    let attrs_len = xh_attrs_len(wire) as usize;
    let start = PREFIX.checked_add(body_len)?;
    let end = start.checked_add(attrs_len)?;
    if end > wire.len() {
        return None;
    }
    let mut at = start;
    while at + 3 <= end {
        let tag = wire[at];
        let rlen = u16::from_le_bytes([wire[at + 1], wire[at + 2]]) as usize;
        let data_start = at + 3;
        let data_end = data_start.checked_add(rlen)?;
        if data_end > end {
            return None;
        }
        if tag == 1 {
            return Some(String::from_utf8_lossy(&wire[data_start..data_end]).into_owned());
        }
        at = data_end;
    }
    None
}


pub fn new_char(kv: &mut Kv, key: &str, kind: &str, s: &str, langtype: &str) -> Result<(), String> {
    let bytes = s.as_bytes();
    if kind == "char/utf8" {
        return new_char_byte(kv, key, bytes, langtype);
    }
    let raw: Vec<u8> = if kind == "char/utf32" {
        s.chars().flat_map(|c| (c as u32).to_le_bytes()).collect()
    } else {
        bytes.to_vec()
    };
    let h = kv.handle();
    let ck = CString::new(key).expect("no NUL in key");
    let lt = langtype_cstr(langtype);
    call_ctor("NewBufferArray", key, |_, _| unsafe {
        kvlangXvalueNewBufferArray(h, ck.as_ptr(), raw.as_ptr(), raw.len() as u64, lt.as_ptr())
    })
}

pub fn new_char_byte(kv: &mut Kv, key: &str, bytes: &[u8], langtype: &str) -> Result<(), String> {
    let h = kv.handle();
    let ck = CString::new(key).expect("no NUL in key");
    let lt = langtype_cstr(langtype);
    call_ctor("NewChar", key, |_, _| unsafe {
        kvlangXvalueNewChar(h, ck.as_ptr(), bytes.as_ptr(), bytes.len() as u32, lt.as_ptr())
    })
}

pub fn new_bool(kv: &mut Kv, key: &str, v: bool, langtype: &str) -> Result<(), String> {
    let h = kv.handle();
    let ck = CString::new(key).expect("no NUL in key");
    let lt = langtype_cstr(langtype);
    call_ctor("NewBool", key, |_, _| unsafe {
        kvlangXvalueNewBool(h, ck.as_ptr(), v as u8, lt.as_ptr())
    })
}

pub fn new_int64(kv: &mut Kv, key: &str, v: i64, langtype: &str) -> Result<(), String> {
    let h = kv.handle();
    let ck = CString::new(key).expect("no NUL in key");
    let lt = langtype_cstr(langtype);
    call_ctor("NewInt64", key, |_, _| unsafe {
        kvlangXvalueNewInt64(h, ck.as_ptr(), v, lt.as_ptr())
    })
}

pub fn new_float64(kv: &mut Kv, key: &str, v: f64, langtype: &str) -> Result<(), String> {
    let h = kv.handle();
    let ck = CString::new(key).expect("no NUL in key");
    let lt = langtype_cstr(langtype);
    call_ctor("NewFloat64", key, |_, _| unsafe {
        kvlangXvalueNewFloat64(h, ck.as_ptr(), v, lt.as_ptr())
    })
}
