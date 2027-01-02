use crate::{function, DOCUMENT, STATE, STEP};
use kvlanglayout::{
    ast::{Func, Param},
    code::{self, StoreCallee},
    ffi, Kv,
};
use std::collections::{BTreeMap, HashMap};
use wasm_encoder::{
    CodeSection, EntityType, ExportKind, ExportSection, FunctionSection, GlobalType, ImportSection, MemoryType, Module,
    TypeSection, ValType,
};

pub const MOUNT: &str = "page/mount";

extern "C" {
    fn browser_value(path: *const u8, length: usize) -> i32;
}

pub fn scalar(kind: &str) -> Result<ValType, String> {
    match kind {
        "int64" => Ok(ValType::I64),
        "bool" => Ok(ValType::I32),
        "[]char/utf32" => Ok(ValType::EXTERNREF),
        _ => Err(format!("unsupported browser type {kind}")),
    }
}

pub struct Key {
    pub address: i32,
    pub kind: ValType,
}

pub struct Call {
    pub index: u32,
    pub inputs: Vec<ValType>,
    pub output: Option<ValType>,
}

#[derive(Default)]
pub struct Program {
    imports: ImportSection,
    strings: HashMap<String, u32>,
    pub keys: HashMap<String, Key>,
    pub calls: HashMap<String, Call>,
    pub events: Vec<String>,
}

impl Program {
    pub fn string(&mut self, text: &str) -> u32 {
        let index = self.strings.len() as u32;
        *self.strings.entry(text.to_owned()).or_insert_with(|| {
            self.imports.import(
                "literal",
                text,
                GlobalType { val_type: ValType::EXTERNREF, mutable: false, shared: false },
            );
            index
        })
    }

    fn allocate(&mut self, library: &mut Kv, path: String, kind: &str) -> Result<(), String> {
        let body = match kind {
            "int64" => &[0; 8][..],
            "bool" => &[0][..],
            _ => return Err(format!("{path}: expected int64 or bool state")),
        };
        ffi::xvalue_to_wire(library, &path, kind, body)?;
        let address = unsafe { browser_value(path.as_ptr(), path.len()) };
        self.keys.insert(path, Key { address, kind: scalar(kind)? });
        Ok(())
    }
}

pub fn state_path(parameter: &Param, index: usize) -> Result<String, String> {
    match parameter.fixed_path() {
        Some(path) if path.starts_with(STATE) && !path[STATE.len()..].contains('/') => Ok(path.to_owned()),
        None if parameter.by_ref == "*" => Ok(format!("{STATE}@int32:{}", index + 1)),
        _ => Err(format!("expected a *T parameter or a key under {STATE}, found {}", parameter.name)),
    }
}

fn page(library: &Kv) -> Result<BTreeMap<String, Func>, String> {
    let mut functions = BTreeMap::new();
    for child in library.list("/lib/page/", false, false) {
        let name = format!("page/{}", child.trim_end_matches('/'));
        let function = code::checked_function(library, &name)?;
        if function.architecture != "wasm32" {
            return Err(format!("{name}: expected on wasm32"));
        }
        if function.sig.params.iter().chain(&function.sig.returns).any(|parameter| parameter.optional) {
            return Err(format!("{name}: browser parameters must be bound"));
        }
        functions.insert(name, function);
    }
    Ok(functions)
}

fn parameters(parameters: &[Param]) -> Result<Vec<ValType>, String> {
    parameters.iter().filter(|p| p.name != DOCUMENT).map(|p| scalar(&p.ty)).collect()
}

pub fn compile(library: &mut Kv) -> Result<Vec<u8>, String> {
    let functions = page(library)?;
    let mount = functions.get(MOUNT).ok_or("expected lib page/ with def mount() on wasm32")?;
    let mut program = Program::default();
    program.allocate(library, STEP.to_owned(), "int64")?;
    for (index, output) in mount.sig.returns.iter().enumerate() {
        if output.name == DOCUMENT {
            continue;
        }
        if !output.effect.is_some_and(|effect| effect.requires_write()) {
            return Err(format!("{MOUNT}: {} must be initialized on every return", output.name));
        }
        program.allocate(library, state_path(output, index)?, &output.ty)?;
    }

    let mut types = TypeSection::new();
    program.imports.import(
        "runtime",
        "memory",
        MemoryType { minimum: 1, maximum: None, memory64: false, shared: false, page_size_log2: None },
    );
    types.ty().function([ValType::EXTERNREF], []);
    program.imports.import("runtime", "written", EntityType::Function(0));
    for member in library.list("/lib/browser/dom/", false, false) {
        if member.ends_with('/') {
            continue;
        }
        let name = format!("browser/dom/{member}");
        let Some(StoreCallee::DefRwkernel(signature)) = code::store_callee(library, &name) else {
            return Err(format!("missing /lib/{name} definition"));
        };
        let inputs = parameters(&signature.params)?;
        let outputs = parameters(&signature.returns)?;
        let index = types.len();
        types.ty().function(inputs.clone(), outputs.clone());
        program.imports.import("runtime", &name, EntityType::Function(index));
        program.calls.insert(name, Call { index, inputs, output: outputs.first().copied() });
    }

    let mut declarations = FunctionSection::new();
    let mut exports = ExportSection::new();
    for (name, function) in &functions {
        let signature = &function.sig;
        let index = types.len();
        declarations.function(index);
        if signature.returns.iter().any(|p| p.name == DOCUMENT) {
            let inputs = parameters(&signature.params)?;
            let expected: &[ValType] = if name == MOUNT { &[] } else { &[ValType::I64] };
            if inputs != expected || signature.params.iter().any(|p| p.by_ref != "*") {
                return Err(format!("{name}: mount takes no inputs, event handlers take one *int64"));
            }
            types.ty().function(inputs, []);
            exports.export(name, ExportKind::Func, index);
            if name != MOUNT {
                program.events.push(name.clone());
            }
        } else {
            let [output] = signature.returns.as_slice() else {
                return Err(format!("{name}: expected one output"));
            };
            if signature.params.iter().chain(&signature.returns).any(|p| p.by_ref != "*")
                || !output.effect.is_some_and(|effect| effect.requires_write() && !effect.reads())
            {
                return Err(format!("{name}: helpers require *T parameters and one write-only result"));
            }
            let inputs = parameters(&signature.params)?;
            let output = Some(scalar(&output.ty)?);
            types.ty().function(inputs.clone(), output);
            program.calls.insert(name.clone(), Call { index, inputs, output });
        }
    }
    if program.calls.contains_key(MOUNT) {
        return Err(format!("{MOUNT} must declare {DOCUMENT} as an output"));
    }

    let mut code = CodeSection::new();
    for (name, function) in functions {
        code.function(&function::compile(&mut program, &name, function).map_err(|e| format!("/lib/{name}/.src:{e}"))?);
    }
    let mut module = Module::new();
    module.section(&types).section(&program.imports).section(&declarations).section(&exports).section(&code);
    Ok(module.finish())
}
