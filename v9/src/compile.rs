use crate::Library;
use std::collections::HashMap;

#[derive(Clone, Copy)]
pub enum Value {
    Input(usize),
    Constant(u64),
    Local(usize),
}

pub enum Instruction {
    Arithmetic(&'static str, Value, Value),
    Call(usize, Vec<Value>),
}

pub struct Implementation {
    pub name: String,
    pub inputs: usize,
    pub source: String,
}

pub struct Kernel {
    pub name: String,
    pub inputs: usize,
    pub instructions: Vec<Instruction>,
    pub implementations: Vec<Implementation>,
    pub results: Vec<Value>,
    pub ctimes: Vec<(String, i64)>,
}

fn signature(
    library: &Library,
    function: &str,
    ctimes: &mut Vec<(String, i64)>,
) -> Result<(usize, usize), String> {
    let name = function.strip_prefix("/lib/").ok_or("expected /lib/foo")?;
    if !ctimes.iter().any(|(source, _)| source == name) {
        ctimes.push((name.to_owned(), library.ctime(name)?));
    }
    let (kind, body) = library.read(&format!("{function}/.text/[0,0]"))?;
    if kind != "rwfunc" || body.len() != 5 || body[4] != 0 {
        return Err(format!("{function}: expected fixed rwfunc"));
    }
    let inputs = u16::from_le_bytes([body[0], body[1]]);
    let outputs = u16::from_le_bytes([body[2], body[3]]);
    if outputs == 0 {
        return Err(format!("{function}: expected at least one output"));
    }
    plain_parameters(library, &format!("{function}/.param"), inputs, outputs)?;
    Ok((inputs.into(), outputs.into()))
}

fn plain_parameters(
    library: &Library,
    base: &str,
    inputs: u16,
    outputs: u16,
) -> Result<(), String> {
    for column in (-i32::from(inputs)..0).chain(1..=i32::from(outputs)) {
        let key = format!("{base}/[0,{column}]");
        let (kind, body) = library.read(&key)?;
        if kind != "def langtype" || body != b"int64" {
            return Err(format!(
                "{key}: expected plain int64, got {}",
                String::from_utf8_lossy(&body)
            ));
        }
    }
    Ok(())
}

fn implementation(
    library: &Library,
    kernel: &mut Kernel,
    name: &str,
    inputs: u16,
) -> Result<usize, String> {
    if let Some(index) = kernel
        .implementations
        .iter()
        .position(|entry| entry.name == name)
    {
        return (kernel.implementations[index].inputs == usize::from(inputs))
            .then_some(index)
            .ok_or_else(|| format!("{name}: inconsistent input count"));
    }
    let base = format!("/lib/{name}");
    let dependency = format!("{name}/.implementation/c");
    let ctime = library.ctime(&dependency)?;
    let (kind, body) = library.read(&base)?;
    let [low, high] = inputs.to_le_bytes();
    if kind != "def rwkernel" || body != [low, high, 1, 0, 0] {
        return Err(format!("{base}: expected fixed scalar signature"));
    }
    plain_parameters(library, &base, inputs, 1)?;
    let text = |field| {
        let key = format!("/lib/{dependency}/{field}");
        let (kind, bytes) = library.read(&key)?;
        if kind != "[]char/utf8" {
            return Err(format!("{key}: expected UTF-8 text"));
        }
        String::from_utf8(bytes).map_err(|error| error.to_string())
    };
    let compiler = text("compiler")?;
    if compiler != "clang" {
        return Err(format!("{name}: cannot fuse C with {compiler}"));
    }
    let source = text("source")?;
    let index = kernel.implementations.len();
    kernel.implementations.push(Implementation {
        name: name.to_string(),
        inputs: inputs.into(),
        source,
    });
    kernel.ctimes.push((dependency, ctime));
    Ok(index)
}

fn reference(key: &str, kind: &str, body: &[u8]) -> Result<String, String> {
    if kind != "rwkernel" || !body.starts_with(&[0; 5]) {
        return Err(format!(
            "{key}: expected a local or parameter slot, got {kind}"
        ));
    }
    let text = str::from_utf8(&body[5..]).map_err(|error| error.to_string())?;
    match text.split_once('\0') {
        Some((name, "int64")) | Some((name, "")) => Ok(name.to_owned()),
        None => Ok(text.to_owned()),
        _ => Err(format!("{key}: ambiguous or non-int64 slot {text:?}")),
    }
}

fn inline(
    library: &Library,
    function: &str,
    arguments: Vec<Value>,
    outputs: usize,
    callers: &mut Vec<String>,
    kernel: &mut Kernel,
) -> Result<Vec<Value>, String> {
    if callers.iter().any(|name| name == function) {
        return Err(format!("recursive call to {function}"));
    }
    callers.push(function.to_owned());
    let mut frame: HashMap<String, Value> = arguments
        .into_iter()
        .enumerate()
        .map(|(index, value)| (format!("*[0,-{}]", index + 1), value))
        .collect();
    let mut results = vec![None; outputs];
    for row in 1.. {
        let slot = |column: i32| format!("{function}/.text/[{row},{column}]");
        let location = slot(0);
        let (kind, body) = library.read(&location)?;
        if body.len() < 5 || body[4] != 0 {
            return Err(format!("{location}: expected a fixed instruction"));
        }
        let target = str::from_utf8(&body[5..]).map_err(|error| error.to_string())?;
        let reads = u16::from_le_bytes([body[0], body[1]]);
        let writes = u16::from_le_bytes([body[2], body[3]]);
        let operation = match (kind.as_str(), target, reads, writes) {
            ("rwkernel", "_return", 0, 0) => {
                callers.pop();
                return results
                    .into_iter()
                    .enumerate()
                    .map(|(index, result)| {
                        result.ok_or_else(|| format!("{location}: missing output {}", index + 1))
                    })
                    .collect();
            }
            ("rwkernel", "_copy", 1, 1) => "copy",
            ("rwkernel", "_add", 2, 1) => "add",
            ("rwkernel", "_sub", 2, 1) => "sub",
            ("rwkernel", "_mul", 2, 1) => "mul",
            ("rwfunc", name, _, _) if !name.starts_with('/') => "call",
            ("rwkernel", name, 1.., 1) if !matches!(name, "_div" | "_mod") => "source",
            _ => {
                return Err(format!(
                    "{location}: unsupported {kind} {target} ({reads} -> {writes})"
                ))
            }
        };
        let mut inputs = Vec::new();
        for column in 1..=reads {
            let key = slot(-i32::from(column));
            let (kind, body) = library.read(&key)?;
            let value = if kind == "int64" {
                Value::Constant(u64::from_le_bytes(
                    body.try_into()
                        .map_err(|_| format!("{key}: invalid int64"))?,
                ))
            } else {
                let name = reference(&key, &kind, &body)?;
                *frame
                    .get(&name)
                    .ok_or_else(|| format!("{key}: nonlocal or undefined read {name}"))?
            };
            inputs.push(value);
        }
        let values = match operation {
            "copy" => inputs,
            "call" => {
                let outputs = usize::from(writes);
                let target = format!("/lib/{target}");
                if signature(library, &target, &mut kernel.ctimes)? != (inputs.len(), outputs) {
                    return Err(format!(
                        "{location}: read/write count mismatch for {target}"
                    ));
                }
                inline(library, &target, inputs, outputs, callers, kernel)
                    .map_err(|reason| format!("{location} -> {reason}"))?
            }
            _ => {
                let index = kernel.instructions.len();
                let instruction = if operation == "source" {
                    let entry =
                        implementation(library, kernel, target, reads).map_err(|reason| {
                            format!("{location}: unsupported rwkernel {target}: {reason}")
                        })?;
                    Instruction::Call(entry, inputs)
                } else {
                    Instruction::Arithmetic(operation, inputs[0], inputs[1])
                };
                kernel.instructions.push(instruction);
                vec![Value::Local(index)]
            }
        };
        for (index, value) in values.into_iter().enumerate() {
            let key = slot(index as i32 + 1);
            let (kind, body) = library.read(&key)?;
            let name = reference(&key, &kind, &body)?;
            if name == "_" {
                continue;
            }
            if let Some(position) = name.strip_prefix("*[0,").and_then(|s| s.strip_suffix(']')) {
                let output = position
                    .parse::<usize>()
                    .ok()
                    .and_then(|n| n.checked_sub(1))
                    .and_then(|n| results.get_mut(n))
                    .ok_or_else(|| format!("{key}: invalid output {name}"))?;
                if output.replace(value).is_some() {
                    return Err(format!("{key}: repeated output {name}"));
                }
            } else if name.is_empty()
                || !name
                    .chars()
                    .all(|character| character.is_alphanumeric() || character == '_')
                || frame.insert(name.clone(), value).is_some()
            {
                return Err(format!("{key}: nonlocal or repeated write {name}"));
            }
        }
    }
    unreachable!()
}

const ROOT_BUILTINS: &[&str] = &[
    "_add", "_and", "_bitand", "_bitor", "_bitxor", "_branch", "_copy", "_div", "_eq", "_ge",
    "_goto", "_gt", "_le", "_lt", "_mod", "_mul", "_neg", "_neq", "_not", "_or", "_return", "_shl",
    "_shr", "_sub",
];

pub fn lower(library: &Library, function: &str) -> Result<Kernel, String> {
    let path = function.strip_prefix("/lib/").ok_or("expected /lib/foo")?;
    let (package, basename) = path
        .rsplit_once('/')
        .map_or((String::new(), path), |(package, name)| {
            (format!("{package}/"), name)
        });
    if path.split('/').any(|part| matches!(part, "" | "." | ".."))
        || !basename.starts_with(|letter: char| letter.is_alphabetic())
        || !basename
            .chars()
            .all(|letter| letter.is_alphanumeric() || letter == '_')
    {
        return Err(format!("{function}: expected a rwfunc basename"));
    }
    let name = format!("{package}_{basename}");
    if ROOT_BUILTINS.contains(&name.as_str()) {
        return Err(format!("{function}: {name} belongs to the root builtins"));
    }
    let mut ctimes = Vec::new();
    let (inputs, outputs) = signature(library, function, &mut ctimes)?;
    let mut kernel = Kernel {
        name,
        inputs,
        instructions: Vec::new(),
        implementations: Vec::new(),
        results: Vec::new(),
        ctimes,
    };
    kernel.results = inline(
        library,
        function,
        (0..inputs).map(Value::Input).collect(),
        outputs,
        &mut Vec::new(),
        &mut kernel,
    )?;
    Ok(kernel)
}
