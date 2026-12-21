use kvspace::xvalue;
use std::os::raw::c_char;
#[link(name = "kvlang_xvalue")]
extern "C" {
    fn kvlangxvalueWriteBody(wire: *mut u8, body: *const u8, length: u64) -> i32;
    fn kvlangxvalueWriteLangtype(wire: *mut u8, length: u64, prefix: c_char, name: *const c_char) -> i32;
}

fn c_new(reference: u8, body: &[u8], langtype: &str) -> Vec<u8> {
    let prefix = match reference {
        xvalue::REF_INLINE => 0,
        xvalue::REF_PTR => b'*',
        xvalue::REF_EXT => b'@',
        _ => panic!("invalid reference {reference}"),
    };
    let name = std::ffi::CString::new(langtype).unwrap();
    let payload = langtype.len() + usize::from(prefix != 0);
    let attributes = if payload == 0 { 0 } else { payload + 3 };
    let length = body.len() as u64;
    let mut value = vec![0; xvalue::HEAD_LEN + body.len() + attributes];
    value[..8].copy_from_slice(&length.to_le_bytes());
    value[8..10].copy_from_slice(&(attributes as u16).to_le_bytes());
    unsafe {
        assert_eq!(kvlangxvalueWriteBody(value.as_mut_ptr(), body.as_ptr(), length), 0);
        assert_eq!(kvlangxvalueWriteLangtype(value.as_mut_ptr(), length, prefix as c_char, name.as_ptr()), 0);
    }
    value
}

fn c_peek(data: &[u8]) -> (u8, Vec<u8>, String) {
    assert!(data.len() >= xvalue::HEAD_LEN, "shorter than one head");
    let mut body_len: u64 = 0;
    for (i, b) in data[..8].iter().enumerate() {
        body_len |= (*b as u64) << (8 * i);
    }
    let attr_len = u16::from_le_bytes([data[8], data[9]]) as usize;
    assert!(
        data[10..10 + xvalue::PADDING_LEN].iter().all(|b| *b == 0),
        "padding must be zero"
    );
    let a = xvalue::HEAD_LEN + body_len as usize;
    assert_eq!(a + attr_len, data.len(), "total length mismatch");
    let attr = &data[a..a + attr_len];
    let mut p = 0usize;
    let mut lt = String::new();
    while p + 3 <= attr.len() {
        let tag = attr[p];
        let rlen = u16::from_le_bytes([attr[p + 1], attr[p + 2]]) as usize;
        assert_ne!(tag, xvalue::BANNED_ATTR_TAG_REALLEN, "tag 2 (old reallen) must not appear");
        if tag == xvalue::ATTR_TAG_LANGTYPE {
            lt = String::from_utf8(attr[p + 3..p + 3 + rlen].to_vec()).unwrap();
        }
        p += 3 + rlen;
    }
    let r#ref = match lt.as_bytes().first() {
        Some(b'*') => xvalue::REF_PTR,
        Some(b'@') => xvalue::REF_EXT,
        _ => xvalue::REF_INLINE,
    };
    (r#ref, data[xvalue::HEAD_LEN..a].to_vec(), lt)
}
struct Checker {
    failures: usize,
}
impl Checker {
    fn eq<T: std::fmt::Debug + PartialEq>(&mut self, name: &str, got: T, want: T) {
        if got == want {
            println!("  PASS {name}");
        } else {
            self.failures += 1;
            println!("  FAIL {name}: got {got:?}, want {want:?}");
        }
    }
}
#[test]
fn wrapper_reads_c_peeks() {
    let mut c = Checker { failures: 0 };
    let none = String::new();
    c.eq(
        "int64",
        c_peek(&xvalue::int64(42)),
        (xvalue::REF_INLINE, 42i64.to_le_bytes().to_vec(), none.clone()),
    );
    c.eq(
        "float64",
        c_peek(&xvalue::float64(1.5)),
        (xvalue::REF_INLINE, 1.5f64.to_le_bytes().to_vec(), none.clone()),
    );
    let s = "héllo";
    c.eq(
        "str",
        c_peek(&xvalue::string(s)),
        (xvalue::REF_INLINE, s.as_bytes().to_vec(), none.clone()),
    );
    c.eq(
        "index",
        c_peek(&xvalue::index()),
        (xvalue::REF_INLINE, Vec::new(), none.clone()),
    );
    c.eq(
        "link",
        c_peek(&xvalue::link("/t/x")),
        (xvalue::REF_PTR, b"\x91t\x11x".to_vec(), "*".to_string()),
    );
    c.eq(
        "ext",
        c_peek(&xvalue::ext("s3://b/k")),
        (xvalue::REF_EXT, b"s3://b/k".to_vec(), "@".to_string()),
    );
    assert_eq!(c.failures, 0, "{} failures", c.failures);
}
#[test]
fn c_new_wrapper_reads() {
    let mut c = Checker { failures: 0 };
    let raw = 7i64.to_le_bytes();
    let enc = c_new(xvalue::REF_INLINE, &raw, "int64");
    c.eq("int64", xvalue::from_wire(&enc), (xvalue::REF_INLINE, &raw[..]));
    let enc = c_new(xvalue::REF_INLINE, "héllo".as_bytes(), "char/utf8");
    c.eq(
        "str",
        xvalue::from_wire(&enc),
        (xvalue::REF_INLINE, "héllo".as_bytes()),
    );
    let enc = c_new(xvalue::REF_PTR, b"\x91t\x11x", "int64");
    c.eq("ptr", xvalue::from_wire(&enc), (xvalue::REF_PTR, &b"\x91t\x11x"[..]));
    let enc = c_new(xvalue::REF_EXT, b"s3://b/k", "");
    c.eq(
        "ext",
        xvalue::from_wire(&enc),
        (xvalue::REF_EXT, &b"s3://b/k"[..]),
    );
    c.eq(
        "garbage",
        xvalue::from_wire(&[0u8, 1, 2, 3]),
        (xvalue::REF_INLINE, &[][..]),
    );
    let mut minimal = vec![1u8, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    minimal.extend_from_slice(&[0u8; 6]);
    minimal.push(42);
    c.eq(
        "minimal",
        xvalue::from_wire(&minimal),
        (xvalue::REF_INLINE, &[42u8][..]),
    );
    assert_eq!(c.failures, 0, "{} failures", c.failures);
}
#[test]
fn shm_roundtrip() {
    let dir = std::env::temp_dir().join(format!("kvspace-c-rs-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("db");
    let kv = kvspace::KVSpace::open(path.to_str().unwrap()).unwrap();
    kv.mkindex("/t/", 0).unwrap();
    kv.set("/t/x", &xvalue::int64(42)).unwrap();
    let v = kv.get("/t/x").unwrap();
    assert_eq!(
        xvalue::from_wire(&v),
        (xvalue::REF_INLINE, &[42, 0, 0, 0, 0, 0, 0, 0][..])
    );
    assert_eq!(kv.list("/t/"), vec!["x".to_string()]);
    for key in ["65", "@int64:65", "%40int64:65", "@bool:true", "@float64.e11m52:0x8000000000000000"] {
        kv.set(&format!("/t/{key}"), &xvalue::int64(1)).unwrap();
        assert!(kv.list("/t/").iter().any(|name| name == key));
    }
    assert_eq!(kv.list("/t/").len(), 6);
    kv.delete("/t/x").unwrap();
    assert!(kv.get("/t/x").is_none());
    drop(kv);
    let _ = std::fs::remove_dir_all(&dir);
}
