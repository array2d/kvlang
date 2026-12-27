pub use kvspace::{binary_path, path_from_binary as pointer_text, HEAD_LENGTH as PREFIX};
use std::ffi::CString;
use std::os::raw::{c_char, c_void};


pub type Handle = *mut c_void;


extern "C" {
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
    fn kvlangXvalueNewInt64(
        handle: *mut c_void,
        key: *const c_char,
        v: i64,
        langtype: *const c_char,
    ) -> *mut u8;
}


#[inline]
pub fn xh_len(data: &[u8]) -> u64 {
    match data.get(0..8) {
        Some(b) => u64::from_le_bytes([b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]]),
        None => 0,
    }
}
#[inline]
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


fn storage_error(operation: &str, key: &str, status: i32) -> String {
    let error = std::io::Error::from_raw_os_error(-status);
    format!("kvspace {operation} {key:?}: {error}")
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


pub fn test_dsn(tag: &str) -> String {
    format!("shm:///tmp/kvlanglayout_{}_{}", tag, std::process::id())
}

pub fn remove_test_store(dsn: &str) {
    let path = dsn.trim_start_matches("shm://");
    for suffix in ["", ".values.body", ".values.head"] {
        let _ = std::fs::remove_file(format!("{path}{suffix}"));
    }
}

pub const SOURCE_DIGEST: u8 = 11;

pub(crate) struct CoordinateTable<'a> {
    space: &'a kvspace::KVSpace,
    anchor: kvspace::Anchor,
}

impl CoordinateTable<'_> {
    pub fn read(&self, row: i32, column: i32) -> Vec<u8> {
        self.space.get_array(&self.anchor, kvspace::Array::Int32(&[row, column]))
            .unwrap_or_else(|status| panic!("{}", storage_error("get", &format!("[{row},{column}]"), status)))
            .unwrap_or_default()
    }

    pub fn write(&self, coordinate: [i32; 2], kind: &str, body: &[u8]) -> Result<(), String> {
        self.space.set_array(&self.anchor, kvspace::Array::Int32(&coordinate), body, &langtype_attributes(kind), 0)
            .map_err(|status| storage_error("set", &format!("{coordinate:?}"), status))
    }
}

fn langtype_attributes(kind: &str) -> Vec<u8> {
    let mut attributes = Vec::with_capacity(3 + kind.len());
    attributes.push(1);
    attributes.extend_from_slice(&(kind.len() as u16).to_le_bytes());
    attributes.extend_from_slice(kind.as_bytes());
    attributes
}

pub struct Kv {
    space: kvspace::KVSpace,
}

impl Kv {
    pub fn conn(address: &str) -> Self {
        Self::try_conn(address).unwrap()
    }

    pub fn handle(&self) -> Handle {
        self.space.handle()
    }

    pub fn try_conn(address: &str) -> Result<Self, String> {
        kvspace::KVSpace::connect(address).map(|space| Self { space })
    }

    pub(crate) fn coordinates(&self, directory: &str) -> Result<CoordinateTable<'_>, String> {
        let anchor = self.space.anchor_of(directory).map_err(|status| storage_error("anchor", directory, status))?;
        Ok(CoordinateTable { space: &self.space, anchor })
    }

    pub fn del(&mut self, key: &str) -> Result<(), String> {
        match self.space.delete(key) {
            Ok(()) | Err(kvspace::KVSPACE_MISSING) => Ok(()),
            Err(status) => Err(storage_error("delete", key, status)),
        }
    }

    pub fn patch_body_u16(&mut self, key: &str, offset: usize, value: u16) -> Result<(), String> {
        self.space.write_body(key, offset, &value.to_le_bytes())
            .map_err(|status| storage_error("patch", key, status))
    }

    pub fn set_implementation_target(&self, key: &str, target: &str, digest: &[u8; 32]) -> Result<(), String> {
        let mut attributes = langtype_attributes("[]char/utf8");
        attributes.push(SOURCE_DIGEST);
        attributes.extend_from_slice(&(digest.len() as u16).to_le_bytes());
        attributes.extend_from_slice(digest);
        self.space.set(key, target.as_bytes(), &attributes, 0)
            .map_err(|status| storage_error("set", key, status))
    }

    pub fn get_one(&self, key: &str) -> Vec<u8> {
        self.space.get(key)
            .unwrap_or_else(|status| panic!("{}", storage_error("get", key, status)))
            .unwrap_or_default()
    }

    pub fn langtype_of(&self, key: &str) -> String {
        wire_langtype(&self.get_one(key)).unwrap_or_default()
    }

    pub fn list(&self, prefix: &str, _expand_ext: bool, _resolve: bool) -> Vec<String> {
        self.space.list(prefix).expect("KVSpace list failed")
    }

    pub fn del_tree(&mut self, prefix: &str) -> Result<(), String> {
        self.space.delete_tree(prefix).map_err(|status| storage_error("delete_tree", prefix, status))
    }

    pub fn copy_tree(&mut self, source: &str, target: &str) -> Result<(), String> {
        self.space.copy_tree(source, target).map_err(|status| storage_error("copy_tree", target, status))
    }

    pub fn mkindex(&mut self, path: &str) -> Result<(), String> {
        self.space.make_index(path).map_err(|status| storage_error("make_index", path, status))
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
    if langtype.is_empty() {
        out[8..10].copy_from_slice(&0u16.to_le_bytes());
        return out;
    }
    let l = langtype.len();
    if l > usize::from(u16::MAX) - 3 {
        return wire.to_vec();
    }
    let attr = langtype_attributes(langtype);
    let alen = u16::try_from(attr.len()).expect("attr region fits u16");
    out[8..10].copy_from_slice(&alen.to_le_bytes());
    out.extend_from_slice(&attr);
    out
}

pub fn xvalue_to_wire(kv: &mut Kv, key: &str, kind: &str, raw: &[u8]) -> Result<(), String> {
    let h = kv.handle();
    let ck = CString::new(key).expect("no NUL in key");
    let lt = langtype_cstr(kind);
    if kind.starts_with("[]char/") {
        return call_ctor("NewBufferArray", key, |_, _| unsafe {
            kvlangXvalueNewBufferArray(
                h, ck.as_ptr(), raw.as_ptr(), raw.len() as u64, lt.as_ptr(),
            )
        });
    }
    if kind.starts_with('[') {
        let dimensions: Vec<u64> = super::kvkind::parse_langtype(kind).0.into_iter().map(|size| size as u64).collect();
        return call_ctor("NewCompactArray", key, |_, _| unsafe {
            kvlangXvalueNewCompactArray(
                h, ck.as_ptr(), dimensions.as_ptr(), dimensions.len() as u32,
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
    kvspace::attribute(wire, 1).map(|data| String::from_utf8_lossy(data).into_owned())
}

pub(crate) fn character_bytes<'a>(kind: &str, text: &'a str) -> std::borrow::Cow<'a, [u8]> {
    if kind == "char/utf32" {
        std::borrow::Cow::Owned(text.chars().flat_map(|c| (c as u32).to_le_bytes()).collect())
    } else {
        std::borrow::Cow::Borrowed(text.as_bytes())
    }
}

pub fn new_char_byte(kv: &mut Kv, key: &str, bytes: &[u8], langtype: &str) -> Result<(), String> {
    let h = kv.handle();
    let ck = CString::new(key).expect("no NUL in key");
    let lt = langtype_cstr(langtype);
    call_ctor("NewChar", key, |_, _| unsafe {
        kvlangXvalueNewChar(h, ck.as_ptr(), bytes.as_ptr(), bytes.len() as u32, lt.as_ptr())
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
