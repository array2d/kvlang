use std::cmp::Ordering;
use std::ffi::{c_char, c_int, c_void, CStr, CString};
pub use kvspace::{HEAD_LENGTH, KVSPACE_MISSING as MISSING, KVSPACE_OK as OK};

pub const ATTR_TAG_LANGTYPE: u8 = 1;

extern "C" {
    fn kvlangXvalueNewT(
        handle: *mut c_void,
        key: *const c_char,
        raw: *const u8,
        raw_length: u32,
        langtype: *const c_char,
    ) -> *mut u8;
    fn kvlangXvalueTextToBytes(
        langtype: *const c_char,
        langtype_length: usize,
        value_text: *const c_char,
        value_text_length: usize,
        output: *mut u8,
        output_capacity: usize,
        output_length: *mut usize,
        failure: *mut c_int,
    ) -> bool;
    fn kvlangXvalueTextFromBytes(
        langtype: *const c_char,
        langtype_length: usize,
        body: *const u8,
        body_length: usize,
        output: *mut c_char,
        output_capacity: usize,
        output_length: *mut usize,
        failure: *mut c_int,
    ) -> bool;
    fn kvlangXvalueTextFailureText(failure: c_int) -> *const c_char;
}

pub struct Store {
    space: kvspace::KVSpace,
}

impl Store {
    pub fn connect(address: &str) -> Option<Self> {
        kvspace::KVSpace::connect(address).ok().map(|space| Self { space })
    }

    pub fn resolve(&self, key: &str) -> Result<Option<Vec<u8>>, c_int> {
        self.space.get(key)
    }

    pub fn delete(&self, key: &str) -> c_int {
        self.space.delete(key).err().unwrap_or(OK)
    }

    pub fn copy(&self, source: &str, destination: &str) -> c_int {
        self.space.copy(source, destination).err().unwrap_or(OK)
    }

    pub fn list(&self, prefix: &str) -> Result<Vec<String>, c_int> {
        let mut names = self.space.list(prefix)?;
        names.sort_by(|left, right| key_order(left, right));
        Ok(names)
    }

    pub fn langtype(&self, wire: &[u8]) -> Option<Vec<u8>> {
        kvspace::attribute(wire, ATTR_TAG_LANGTYPE).map(<[u8]>::to_vec)
    }

    pub fn head_fields(wire: &[u8]) -> (u64, u16) {
        let body_length = u64::from_le_bytes(wire[0..8].try_into().unwrap());
        let attribute_length = u16::from_le_bytes([wire[8], wire[9]]);
        (body_length, attribute_length)
    }

    pub fn body(wire: &[u8]) -> &[u8] {
        let (body_length, _) = Self::head_fields(wire);
        let end = HEAD_LENGTH + body_length as usize;
        &wire[HEAD_LENGTH..end.min(wire.len())]
    }

    pub fn write_text(&self, key: &str, langtype: &str, text: &str) -> Result<(), String> {
        let name = CString::new(key).map_err(|_| "key contains NUL".to_string())?;
        let language_type = CString::new(langtype).map_err(|_| "langtype contains NUL".to_string())?;
        let value_text = CString::new(text).map_err(|_| "value contains NUL".to_string())?;
        let mut failure: c_int = 0;
        let mut body_length: usize = 0;
        let first = unsafe {
            kvlangXvalueTextToBytes(
                language_type.as_ptr(),
                langtype.len(),
                value_text.as_ptr(),
                text.len(),
                std::ptr::null_mut(),
                0,
                &mut body_length,
                &mut failure,
            )
        };
        if !first {
            return Err(failure_text(failure));
        }
        let mut body = vec![0u8; body_length];
        let second = unsafe {
            kvlangXvalueTextToBytes(
                language_type.as_ptr(),
                langtype.len(),
                value_text.as_ptr(),
                text.len(),
                body.as_mut_ptr(),
                body.len(),
                &mut body_length,
                &mut failure,
            )
        };
        if !second {
            return Err(failure_text(failure));
        }
        if body_length > u32::MAX as usize {
            return Err("body exceeds 4GiB".to_string());
        }
        let wire = unsafe {
            kvlangXvalueNewT(
                self.space.handle(),
                name.as_ptr(),
                body.as_ptr(),
                body_length as u32,
                language_type.as_ptr(),
            )
        };
        if wire.is_null() {
            return Err("write failed".to_string());
        }
        Ok(())
    }

    pub fn read_text(&self, key: &str) -> Result<Option<(String, String)>, String> {
        let wire = match self.resolve(key) {
            Ok(Some(wire)) => wire,
            Ok(None) => return Ok(None),
            Err(status) => return Err(format!("resolve failed: {status}")),
        };
        let langtype = self
            .langtype(&wire)
            .ok_or_else(|| "key has no langtype record".to_string())?;
        let body = Self::body(&wire);
        let mut failure: c_int = 0;
        let mut text_length: usize = 0;
        let first = unsafe {
            kvlangXvalueTextFromBytes(
                langtype.as_ptr() as *const c_char,
                langtype.len(),
                body.as_ptr(),
                body.len(),
                std::ptr::null_mut(),
                0,
                &mut text_length,
                &mut failure,
            )
        };
        if !first {
            return Err(failure_text(failure));
        }
        let mut output = vec![0u8; text_length + 1];
        let second = unsafe {
            kvlangXvalueTextFromBytes(
                langtype.as_ptr() as *const c_char,
                langtype.len(),
                body.as_ptr(),
                body.len(),
                output.as_mut_ptr() as *mut c_char,
                output.len(),
                &mut text_length,
                &mut failure,
            )
        };
        if !second {
            return Err(failure_text(failure));
        }
        output.truncate(text_length);
        Ok(Some((
            String::from_utf8_lossy(&langtype).into_owned(),
            String::from_utf8_lossy(&output).into_owned(),
        )))
    }
}

fn failure_text(failure: c_int) -> String {
    let text = unsafe { kvlangXvalueTextFailureText(failure) };
    if text.is_null() {
        return format!("text conversion failed: {failure}");
    }
    unsafe { CStr::from_ptr(text) }.to_string_lossy().into_owned()
}

fn coordinate(name: &str) -> Option<(i32, i32)> {
    let (row, column) = name.strip_prefix("@[2]int32:")?.split_once(',')?;
    Some((row.parse().ok()?, column.parse().ok()?))
}

pub fn display_member(name: &str) -> String {
    let Some((_, values)) = name.strip_prefix("@[").and_then(|array| array.split_once(':')) else {
        return name.to_owned();
    };
    match values.strip_suffix('/') {
        Some(elements) => format!("[{elements}]/"),
        None => format!("[{values}]"),
    }
}

fn key_order(left: &str, right: &str) -> Ordering {
    match (coordinate(left), coordinate(right)) {
        (Some(first), Some(second)) => first.cmp(&second),
        (Some(_), None) => Ordering::Less,
        (None, Some(_)) => Ordering::Greater,
        (None, None) => left.cmp(right),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn coordinates_use_signed_row_and_column_order() {
        let mut names = ["[0,1]", "@[2]int32:10,0", "@[2]int32:1,1", "@[2]int32:1,-10", "@[2]int32:1,-2"];
        names.sort_by(|left, right| key_order(left, right));
        assert_eq!(names.map(display_member), ["[1,-10]", "[1,-2]", "[1,1]", "[10,0]", "[0,1]"]);
        assert_eq!(coordinate("[0,1]"), None);
        assert_eq!(coordinate("@[2]uint32:0,1"), None);
        assert_eq!(coordinate("@[2]int32:0,1/"), None);
        assert_eq!(display_member("@[2]int32:0,1/"), "[0,1]/");
        assert_eq!(display_member("@[1]bool:true"), "[true]");
        assert_eq!(display_member("@[3]uint8:1,2,3"), "[1,2,3]");
        assert_eq!(display_member("@uint64:4"), "@uint64:4");
    }
}
