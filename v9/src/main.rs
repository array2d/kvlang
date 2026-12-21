mod compile;
mod printer;

use std::ffi::{c_char, c_void, CString};
use std::process::ExitCode;
use std::{ptr, slice};

extern "C" {
    fn kvspaceConnect(connection: *const c_char) -> *mut c_void;
    fn kvspaceClose(handle: *mut c_void);
    fn kvspaceResolveOffset(
        handle: *mut c_void,
        key: *const c_char,
        anchor: *const c_void,
        offset: *mut u64,
    ) -> i32;
    fn kvspaceXvalueInProcessAddress(handle: *mut c_void) -> *const u8;
    fn kvspaceXvalueGetAttr(
        wire: *const u8,
        length: u64,
        tag: u8,
        data: *mut *const u8,
        size: *mut u16,
    ) -> i32;
    fn kvlangXvalueNewBufferArray(
        handle: *mut c_void,
        key: *const c_char,
        data: *const u8,
        size: u64,
        language_type: *const c_char,
    ) -> *mut u8;
}

struct Library(*mut c_void);

impl Drop for Library {
    fn drop(&mut self) {
        unsafe { kvspaceClose(self.0) }
    }
}

impl Library {
    fn read(&self, key: &str) -> Result<(String, Vec<u8>), String> {
        let path = CString::new(key).map_err(|error| error.to_string())?;
        let mut offset = 0;
        unsafe {
            let status = kvspaceResolveOffset(self.0, path.as_ptr(), ptr::null(), &mut offset);
            if status != 0 {
                return Err(format!("{key}: KVSpace resolve {status}"));
            }
            let address = kvspaceXvalueInProcessAddress(self.0).add(offset as usize);
            let length = u64::from_le(address.cast::<u64>().read_unaligned());
            let attributes = u16::from_le(address.add(8).cast::<u16>().read_unaligned());
            let mut language_type = ptr::null();
            let mut size = 0;
            if kvspaceXvalueGetAttr(
                address,
                16 + length + u64::from(attributes),
                1,
                &mut language_type,
                &mut size,
            ) != 0
            {
                return Err(format!("{key}: missing langtype"));
            }
            let kind = str::from_utf8(slice::from_raw_parts(language_type, size.into()))
                .map_err(|error| error.to_string())?;
            Ok((
                kind.to_owned(),
                slice::from_raw_parts(address.add(16), length as usize).to_vec(),
            ))
        }
    }

    fn ctime(&self, key: &str) -> Result<i64, String> {
        let (kind, body) = self.read(key)?;
        if kind != "int64" || body.len() != 8 {
            return Err(format!("{key}: expected int64 ctime"));
        }
        Ok(i64::from_le_bytes(body.try_into().unwrap()))
    }

    fn publish(&self, key: &str, image: &[u8]) -> Result<(), String> {
        let path = CString::new(key).unwrap();
        let language_type = CString::new(format!("[{}]uint8", image.len())).unwrap();
        let stored = unsafe {
            kvlangXvalueNewBufferArray(
                self.0,
                path.as_ptr(),
                image.as_ptr(),
                image.len() as u64,
                language_type.as_ptr(),
            )
        };
        if stored.is_null() {
            return Err(format!("{key}: KVSpace write failed"));
        }
        Ok(())
    }
}

fn run(arguments: &[String]) -> Result<(), String> {
    let (action, connection, function) = match arguments {
        [action, connection, function] if matches!(action.as_str(), "check" | "compile") =>
            (action.as_str(), connection, function),
        [action, connection, function, language] if action == "emit" && matches!(language.as_str(), "llvm" | "cuda") =>
            (language.as_str(), connection, function),
        _ => return Err("usage: v9 check|compile <connection> /lib/foo | v9 emit <connection> /lib/foo llvm|cuda".into()),
    };
    let connection = CString::new(connection.as_str()).unwrap();
    let library = Library(unsafe { kvspaceConnect(connection.as_ptr()) });
    if library.0.is_null() {
        return Err("KVSpace connection failed".into());
    }
    let kernel = compile::lower(&library, function)?;
    match action {
        "check" => println!(
            "{function} -> {} (reads={}, writes={}, operations={})",
            kernel.name,
            kernel.inputs,
            kernel.results.len(),
            kernel.instructions.len()
        ),
        "llvm" => print!("{}", printer::llvm(&kernel)),
        "cuda" => print!("{}", printer::cuda(&kernel)?),
        "compile" => {
            let image = printer::build(&kernel)?;
            let key = format!("/rwkernel/llvm/{}", kernel.name);
            for (source, ctime) in &kernel.ctimes {
                if library.ctime(source)? != *ctime {
                    return Err(format!("{source}: changed during compilation"));
                }
            }
            library.publish(&key, &image)?;
            println!("{key}");
        }
        _ => unreachable!(),
    }
    Ok(())
}

fn main() -> ExitCode {
    match run(&std::env::args().skip(1).collect::<Vec<_>>()) {
        Ok(()) => ExitCode::SUCCESS,
        Err(reason) => {
            eprintln!("v9: {reason}");
            ExitCode::FAILURE
        }
    }
}
