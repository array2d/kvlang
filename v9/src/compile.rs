use crate::Library;
use std::collections::HashMap;

#[derive(Clone, Copy)]
pub enum Value {
    Input(usize),
    Constant(u64),
    Local(usize),
}

pub struct Kernel {
    pub name: String,
    pub inputs: usize,
    pub instructions: Vec<(&'static str, Value, Value)>,
    pub result: Value,
}

fn signature(library: &Library, function: &str) -> Result<usize, String> {
    let (kind, body) = library.read(&format!("{function}/.text/[0,0]"))?;
    if kind != "rwfunc" || body.len() != 5 || body[2..] != [1, 0, 0] {
        return Err(format!("{function}: expected fixed rwfunc with one output"));
    }
    let count = u16::from_le_bytes([body[0], body[1]]);
    for column in (-i32::from(count)..0).chain([1]) {
        let key = format!("{function}/.param/[0,{column}]");
        let (kind, body) = library.read(&key)?;
        if kind != "def langtype" || body != b"int64" {
            return Err(format!(
                "{key}: expected plain int64, got {}",
                String::from_utf8_lossy(&body)
            ));
        }
    }
    Ok(count.into())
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
    callers: &mut Vec<String>,
    instructions: &mut Vec<(&'static str, Value, Value)>,
) -> Result<Value, String> {
    if callers.iter().any(|name| name == function) {
        return Err(format!("recursive call to {function}"));
    }
    callers.push(function.to_owned());
    let mut frame: HashMap<String, Value> = arguments
        .into_iter()
        .enumerate()
        .map(|(index, value)| (format!("*[0,-{}]", index + 1), value))
        .collect();
    let mut result = None;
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
                return result.ok_or_else(|| format!("{location}: missing output"));
            }
            ("rwkernel", "_copy", 1, 1) => "copy",
            ("rwkernel", "_add", 2, 1) => "add",
            ("rwkernel", "_sub", 2, 1) => "sub",
            ("rwkernel", "_mul", 2, 1) => "mul",
            ("rwfunc", name, _, 1) if name.starts_with("/lib/") => "call",
            _ => {
                return Err(format!(
                    "{location}: unsupported {kind} {target} ({reads} -> {writes})"
                ))
            }
        };
        if result.is_some() {
            return Err(format!("{location}: instruction after output write"));
        }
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
        let value = match operation {
            "copy" => inputs[0],
            "call" => {
                if signature(library, target)? != inputs.len() {
                    return Err(format!("{location}: argument count mismatch for {target}"));
                }
                inline(library, target, inputs, callers, instructions)
                    .map_err(|reason| format!("{location} -> {reason}"))?
            }
            _ => {
                let index = instructions.len();
                instructions.push((operation, inputs[0], inputs[1]));
                Value::Local(index)
            }
        };
        let key = slot(1);
        let (kind, body) = library.read(&key)?;
        let name = reference(&key, &kind, &body)?;
        if name == "*[0,1]" {
            result = Some(value);
        } else if name.is_empty()
            || !name
                .chars()
                .all(|character| character.is_alphanumeric() || character == '_')
            || frame.insert(name.clone(), value).is_some()
        {
            return Err(format!("{key}: nonlocal or repeated write {name}"));
        }
    }
    unreachable!()
}

pub fn lower(library: &Library, function: &str) -> Result<Kernel, String> {
    let path = function.strip_prefix("/lib/").ok_or("expected /lib/foo")?;
    let (package, basename) = path
        .rsplit_once('/')
        .map_or((String::new(), path), |(package, name)| {
            (format!("{package}/"), name)
        });
    if path.split('/').any(|part| matches!(part, "" | "." | ".."))
        || !basename.starts_with(|letter: char| letter.is_ascii_alphabetic())
        || !basename
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || byte == b'_')
    {
        return Err(format!("{function}: expected an ASCII rwfunc basename"));
    }
    let inputs = signature(library, function)?;
    let mut instructions = Vec::new();
    let result = inline(
        library,
        function,
        (0..inputs).map(Value::Input).collect(),
        &mut Vec::new(),
        &mut instructions,
    )?;
    Ok(Kernel {
        name: format!("{package}_{basename}"),
        inputs,
        instructions,
        result,
    })
}
