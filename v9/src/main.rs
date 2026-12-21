mod compile;
mod printer;

use std::ffi::{c_char, c_void, CString};
use std::process::ExitCode;
use std::{ptr, slice};

const LANGTYPE: u8 = 1;
const ARCHITECTURE: u8 = 3;
const ARGUMENT_COUNTS: u8 = 4;
const SOURCE_CTIMES: u8 = 5;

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
    fn kvlangxvalueNew(
        handle: *mut c_void,
        key: *const c_char,
        body_length: u64,
        attributes_length: u16,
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
                LANGTYPE,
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

    fn ctime(&self, name: &str) -> Result<i64, String> {
        let key = format!("/lib/{name}/‥ctime");
        let (kind, body) = self.read(&key)?;
        if kind != "int64" || body.len() != 8 {
            return Err(format!("{key}: expected int64 ctime"));
        }
        Ok(i64::from_le_bytes(body.try_into().unwrap()))
    }

    fn publish(
        &self,
        key: &str,
        kernel: &compile::Kernel,
        architecture: &str,
        code: &[u8],
    ) -> Result<(), String> {
        let mut sources = Vec::new();
        for (source, ctime) in &kernel.ctimes {
            sources.extend_from_slice(&ctime.to_le_bytes());
            sources.extend_from_slice(source.as_bytes());
            sources.push(0);
        }
        let language_type = format!("[{}]uint8", code.len());
        let mut counts = [0; 4];
        counts[..2].copy_from_slice(&(kernel.inputs as u16).to_le_bytes());
        counts[2..].copy_from_slice(&(kernel.results.len() as u16).to_le_bytes());
        let mut attributes = Vec::new();
        for (tag, value) in [
            (LANGTYPE, language_type.as_bytes()),
            (ARCHITECTURE, architecture.as_bytes()),
            (ARGUMENT_COUNTS, &counts[..]),
            (SOURCE_CTIMES, &sources[..]),
        ] {
            let length =
                u16::try_from(value.len()).map_err(|_| format!("{key}: attribute too long"))?;
            attributes.push(tag);
            attributes.extend_from_slice(&length.to_le_bytes());
            attributes.extend_from_slice(value);
        }
        let size = u16::try_from(attributes.len())
            .map_err(|_| format!("{key}: attributes exceed 65535 bytes"))?;
        for (source, ctime) in &kernel.ctimes {
            if self.ctime(source)? != *ctime {
                return Err(format!("{source}: changed during compilation"));
            }
        }
        let path = CString::new(key).unwrap();
        unsafe {
            let wire = kvlangxvalueNew(self.0, path.as_ptr(), code.len() as u64, size);
            if wire.is_null() {
                return Err(format!("{key}: KVSpace allocation failed"));
            }
            ptr::copy_nonoverlapping(code.as_ptr(), wire.add(16), code.len());
            ptr::copy_nonoverlapping(
                attributes.as_ptr(),
                wire.add(16 + code.len()),
                attributes.len(),
            );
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
        "check" => {
            if !kernel.implementations.is_empty() {
                printer::build(&kernel)?;
            }
            println!(
                "{function} -> {} (reads={}, writes={}, operations={})",
                kernel.name,
                kernel.inputs,
                kernel.results.len(),
                kernel.instructions.len()
            );
        }
        "llvm" => print!("{}", printer::llvm(&kernel)?),
        "cuda" => print!("{}", printer::cuda(&kernel)?),
        "compile" => {
            let (architecture, code) = printer::build(&kernel)?;
            let key = format!("/rwkernel/llvm/{}", kernel.name);
            library.publish(&key, &kernel, architecture, &code)?;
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
