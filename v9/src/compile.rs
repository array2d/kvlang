use crate::Library;
use std::collections::{BTreeMap, HashMap};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Scalar {
    Integer,
    Boolean,
    Float,
}
use Scalar::*;

fn scalar(text: &str) -> Result<Scalar, String> {
    match text {
        "int64" => Ok(Integer),
        "bool" => Ok(Boolean),
        "float64" => Ok(Float),
        _ => Err(format!("unsupported scalar {text}")),
    }
}

#[derive(Clone, Copy)]
pub enum Value {
    Constant(i64, Scalar),
    Slot(usize),
}

pub enum Operation {
    Copy,
    Binary(&'static str),
    Source(usize),
    Call(usize),
    Tail,
    Jump(usize),
    Branch(usize, usize),
    Return,
}

pub struct Instruction {
    pub operation: Operation,
    pub reads: Vec<Value>,
    pub writes: Vec<usize>,
}

pub struct Function {
    pub name: String,
    pub inputs: usize,
    pub outputs: usize,
    pub slots: Vec<Scalar>,
    pub rows: BTreeMap<usize, Instruction>,
}

impl Function {
    pub fn tail_rows(&self) -> impl Iterator<Item = u32> + '_ {
        self.rows.iter().filter_map(|(&row, step)| {
            matches!(step.operation, Operation::Tail).then_some(row as u32)
        })
    }

    pub fn results(&self) -> std::ops::Range<usize> {
        self.inputs..self.inputs + self.outputs
    }
}

pub struct Implementation {
    pub name: String,
    pub inputs: usize,
    pub kind: Scalar,
    pub source: String,
}

pub struct Kernel {
    pub name: String,
    pub functions: Vec<Function>,
    pub implementations: Vec<Implementation>,
    pub ctimes: Vec<(String, i64)>,
}

fn parameters(
    library: &Library,
    base: &str,
    reads: usize,
    writes: usize,
) -> Result<Vec<Scalar>, String> {
    (1..=reads)
        .map(|i| -(i as i32))
        .chain(1..=writes as i32)
        .map(|column| {
            let key = format!("{base}/[0,{column}]");
            let (kind, body) = library.read(&key)?;
            if kind != "def langtype" {
                return Err(format!("{key}: expected def langtype"));
            }
            scalar(&String::from_utf8_lossy(&body)).map_err(|reason| format!("{key}: {reason}"))
        })
        .collect()
}

fn implementation(
    library: &Library,
    kernel: &mut Kernel,
    name: &str,
    inputs: usize,
) -> Result<usize, String> {
    if let Some(index) = kernel
        .implementations
        .iter()
        .position(|entry| entry.name == name)
    {
        return (kernel.implementations[index].inputs == inputs)
            .then_some(index)
            .ok_or("inconsistent input count".into());
    }
    let base = format!("/lib/{name}");
    let dependency = format!("{name}/.implementation/c");
    let ctime = library.ctime(&dependency)?;
    let (kind, body) = library.read(&base)?;
    let [low, high] = (inputs as u16).to_le_bytes();
    if kind != "def rwkernel" || body != [low, high, 1, 0, 0] {
        return Err(format!("{base}: expected fixed scalar signature"));
    }
    let types = parameters(library, &base, inputs, 1)?;
    let kind = types[0];
    if kind == Boolean || types.iter().any(|&ty| ty != kind) {
        return Err("expected homogeneous int64 or float64 signature".into());
    }
    let compiler = library.text(&format!("/lib/{dependency}/compiler"))?;
    if compiler != "clang" {
        return Err(format!("cannot fuse C with {compiler}"));
    }
    let source = library.text(&format!("{base}.src"))?;
    let index = kernel.implementations.len();
    kernel.implementations.push(Implementation {
        name: name.to_owned(),
        inputs,
        kind,
        source,
    });
    kernel.ctimes.push((dependency, ctime));
    Ok(index)
}

fn reference(kind: &str, body: &[u8]) -> Result<(String, Option<Scalar>), String> {
    if kind != "rwkernel" || !body.starts_with(&[0; 5]) {
        return Err(format!("expected a local or parameter slot, got {kind}"));
    }
    let text = str::from_utf8(&body[5..]).map_err(|e| e.to_string())?;
    let (name, ty) = text.split_once('\0').unwrap_or((text, ""));
    let annotation = if ty.is_empty() {
        None
    } else {
        Some(scalar(ty)?)
    };
    Ok((name.to_owned(), annotation))
}

#[derive(Default)]
struct Frame {
    names: HashMap<String, usize>,
    types: Vec<Scalar>,
    rows: BTreeMap<usize, Instruction>,
}

impl Frame {
    fn read(
        &self,
        library: &Library,
        key: &str,
        inputs: usize,
        outputs: usize,
    ) -> Result<Value, String> {
        let (kind, body) = library.read(key)?;
        match kind.as_str() {
            "int64" | "float64" => Ok(Value::Constant(
                i64::from_le_bytes(body.try_into().map_err(|_| "invalid word")?),
                scalar(&kind)?,
            )),
            "bool" if matches!(body.as_slice(), [0 | 1]) => {
                Ok(Value::Constant(body[0].into(), Boolean))
            }
            _ => {
                let (name, annotation) = reference(&kind, &body)?;
                let index = *self
                    .names
                    .get(&name)
                    .ok_or_else(|| format!("nonlocal or undefined read {name}"))?;
                if (inputs..inputs + outputs).contains(&index)
                    || annotation.is_some_and(|ty| ty != self.types[index])
                {
                    return Err(format!("invalid read {name}"));
                }
                Ok(Value::Slot(index))
            }
        }
    }

    fn write(
        &mut self,
        library: &Library,
        key: &str,
        inputs: usize,
        ty: Scalar,
    ) -> Result<usize, String> {
        let (kind, body) = library.read(key)?;
        let (name, annotation) = reference(&kind, &body)?;
        if annotation.is_some_and(|declared| declared != ty) {
            return Err(format!("wrong result type for {name}"));
        }
        if let Some(&index) = self.names.get(&name) {
            if index < inputs || self.types[index] != ty {
                return Err(format!("invalid write {name}"));
            }
            return Ok(index);
        }
        if name.is_empty() || !name.chars().all(|c| c.is_alphanumeric() || c == '_') {
            return Err(format!("nonlocal write {name}"));
        }
        let index = self.types.len();
        if name != "_" {
            self.names.insert(name, index);
        }
        self.types.push(ty);
        Ok(index)
    }
}

fn primitive(name: &str) -> Option<(&'static str, usize)> {
    Some(match name {
        "_copy" => ("copy", 1),
        "_neg" => ("sub", 1),
        "_not" => ("xor", 1),
        "_add" => ("add", 2),
        "_sub" => ("sub", 2),
        "_mul" => ("mul", 2),
        "_div" => ("sdiv", 2),
        "_mod" => ("srem", 2),
        "_eq" => ("icmp eq", 2),
        "_neq" => ("icmp ne", 2),
        "_lt" => ("icmp slt", 2),
        "_le" => ("icmp sle", 2),
        "_gt" => ("icmp sgt", 2),
        "_ge" => ("icmp sge", 2),
        "_and" | "_bitand" => ("and", 2),
        "_or" | "_bitor" => ("or", 2),
        "_bitxor" => ("xor", 2),
        "_shl" => ("shl", 2),
        "_shr" => ("ashr", 2),
        _ => return None,
    })
}

fn instruction(
    library: &Library,
    kernel: &mut Kernel,
    owner: usize,
    frame: &mut Frame,
    row: usize,
) -> Result<Instruction, String> {
    use Operation::*;
    let function = &kernel.functions[owner];
    let (inputs, outputs) = (function.inputs, function.outputs);
    let path = format!("/lib/{}/.text/[{row},", function.name);
    let slot = |column: i32| format!("{path}{column}]");
    let (kind, body) = library.read(&slot(0))?;
    if body.len() < 5 || body[4] != 0 {
        return Err("expected a fixed instruction".into());
    }
    let target = str::from_utf8(&body[5..]).map_err(|e| e.to_string())?;
    let count = u16::from_le_bytes([body[0], body[1]]) as usize;
    let results = u16::from_le_bytes([body[2], body[3]]) as usize;
    let unsupported = || format!("unsupported {kind} {target} ({count} -> {results})");
    let mut reads = Vec::new();
    let mut types = Vec::new();
    let (operation, expected, output) = match (kind.as_str(), target, count, results) {
        ("rwkernel", "_return", 0, 0) => {
            return Ok(Instruction {
                operation: Return,
                reads: function.results().map(Value::Slot).collect(),
                writes: vec![],
            })
        }
        ("rwkernel", "_goto", 1, 0) | ("rwkernel", "_branch", 3, 0) => {
            let destination = |i| match frame.read(library, &slot(i), inputs, outputs)? {
                Value::Constant(n, Integer) if n > 0 && n <= i32::MAX as i64 => Ok(n as usize),
                _ => Err("invalid branch target".to_owned()),
            };
            if count == 1 {
                return Ok(Instruction {
                    operation: Jump(destination(-1)?),
                    reads,
                    writes: vec![],
                });
            }
            (
                Branch(destination(-2)?, destination(-3)?),
                vec![Boolean],
                vec![],
            )
        }
        ("rwfunc", name, _, _) if !name.starts_with('/') => {
            let child = if name == function.name {
                owner
            } else {
                load(library, kernel, name)?
            };
            let callee = &kernel.functions[child];
            if (count, results) != (callee.inputs, callee.outputs) {
                return Err(format!("read/write count mismatch for {name}"));
            }
            (
                if child == owner { Tail } else { Call(child) },
                callee.slots[..count].to_vec(),
                callee.slots[callee.results()].to_vec(),
            )
        }
        ("rwkernel", name, 1.., 1) if primitive(name).is_some() => {
            let (operation, arity) = primitive(name).unwrap();
            if arity != count {
                return Err(unsupported());
            }
            let left = frame.read(library, &slot(-1), inputs, outputs)?;
            let input = match name {
                "_copy" | "_eq" | "_neq" => match left {
                    Value::Constant(_, ty) => ty,
                    Value::Slot(index) => frame.types[index],
                },
                "_and" | "_or" | "_not" => Boolean,
                _ => Integer,
            };
            if input == Float && name != "_copy" {
                return Err(unsupported());
            }
            reads.push(left);
            let result = if operation.starts_with("icmp") {
                Boolean
            } else {
                input
            };
            (
                if name == "_copy" {
                    Copy
                } else {
                    Binary(operation)
                },
                vec![input; count],
                vec![result],
            )
        }
        ("rwkernel", name, 1.., 1) => {
            let index = implementation(library, kernel, name, count)
                .map_err(|reason| format!("{}: {reason}", unsupported()))?;
            let ty = kernel.implementations[index].kind;
            (Source(index), vec![ty; count], vec![ty])
        }
        _ => return Err(unsupported()),
    };
    for column in reads.len()..expected.len() {
        reads.push(frame.read(library, &slot(-(column as i32) - 1), inputs, outputs)?);
    }
    for value in &reads {
        types.push(match *value {
            Value::Constant(_, ty) => ty,
            Value::Slot(index) => frame.types[index],
        });
    }
    let promote = matches!(operation, Source(_))
        && expected[0] == Float
        && types.iter().all(|&ty| ty == Integer || ty == Float);
    if types != expected && !promote {
        return Err(format!("{target}: expected {expected:?}, got {types:?}"));
    }
    if target == "_neg" {
        reads.insert(0, Value::Constant(0, Integer));
    }
    if target == "_not" {
        reads.push(Value::Constant(1, Boolean));
    }
    let writes = output
        .into_iter()
        .enumerate()
        .map(|(i, ty)| frame.write(library, &slot(i as i32 + 1), inputs, ty))
        .collect::<Result<Vec<_>, _>>()?;
    Ok(Instruction {
        operation,
        reads,
        writes,
    })
}

fn load(library: &Library, kernel: &mut Kernel, name: &str) -> Result<usize, String> {
    use Operation::*;
    if let Some(index) = kernel.functions.iter().position(|f| f.name == name) {
        return (!kernel.functions[index].rows.is_empty())
            .then_some(index)
            .ok_or_else(|| format!("mutual recursion through {name}"));
    }
    let path = format!("/lib/{name}");
    let owner = kernel.functions.len();
    kernel.ctimes.push((name.to_owned(), library.ctime(name)?));
    let (kind, body) = library.read(&format!("{path}/.text/[0,0]"))?;
    if kind != "rwfunc" || body.len() != 5 || body[4] != 0 {
        return Err(format!("{path}: expected fixed rwfunc"));
    }
    let inputs = u16::from_le_bytes([body[0], body[1]]) as usize;
    let outputs = u16::from_le_bytes([body[2], body[3]]) as usize;
    if outputs == 0 {
        return Err(format!("{path}: expected at least one output"));
    }
    let slots = parameters(library, &format!("{path}/.param"), inputs, outputs)?;
    let mut frame = Frame {
        types: slots.clone(),
        ..Frame::default()
    };
    for (index, column) in (1..=inputs)
        .map(|n| -(n as i32))
        .chain(1..=outputs as i32)
        .enumerate()
    {
        frame.names.insert(format!("*[0,{column}]"), index);
    }
    kernel.functions.push(Function {
        name: name.to_owned(),
        inputs,
        outputs,
        slots,
        rows: BTreeMap::new(),
    });
    let mut pending = vec![(1, vec![true; inputs])];
    let mut incoming = HashMap::<usize, Vec<bool>>::new();
    while let Some((row, mut defined)) = pending.pop() {
        let location = format!("{path}/.text/[{row},0]");
        if let Some(previous) = incoming.get_mut(&row) {
            let mut changed = false;
            for (slot, was) in previous.iter_mut().enumerate() {
                if *was && !defined.get(slot).copied().unwrap_or(false) {
                    *was = false;
                    changed = true;
                }
            }
            if !changed {
                continue;
            }
            defined.clone_from(previous);
        } else {
            incoming.insert(row, defined.clone());
            let step = instruction(library, kernel, owner, &mut frame, row)
                .map_err(|error| format!("{location}: {error}"))?;
            frame.rows.insert(row, step);
        }
        let step = &frame.rows[&row];
        defined.resize(frame.types.len(), false);
        for value in &step.reads {
            if let Value::Slot(slot) = *value {
                if !defined[slot] {
                    return Err(format!(
                        "{location}: read or return before assignment (slot {slot})"
                    ));
                }
            }
        }
        for &slot in &step.writes {
            defined[slot] = true;
        }
        match step.operation {
            Return => {}
            Jump(to) => pending.push((to, defined)),
            Branch(yes, no) => {
                pending.push((no, defined.clone()));
                pending.push((yes, defined));
            }
            _ => pending.push((row + 1, defined)),
        }
    }
    let function = &mut kernel.functions[owner];
    let mut retained = Vec::new();
    for (&row, step) in &frame.rows {
        if !matches!(step.operation, Tail) {
            continue;
        }
        let mut next = row + 1;
        for _ in 0..frame.rows.len() {
            match frame.rows[&next].operation {
                Jump(to) => next = to,
                _ => break,
            }
        }
        if !matches!(frame.rows[&next].operation, Return)
            || !step.writes.iter().copied().eq(function.results())
        {
            let reason = match frame.rows[&next].operation {
                Return => "outputs are not forwarded in order".to_owned(),
                Binary(op) => format!("row {next} still computes {op}"),
                Call(_) | Tail => format!("row {next} still calls a function"),
                _ => format!("row {next} still needs the caller"),
            };
            retained.push(format!(
                "{path}/.text/[{row},0]: non-tail recursion, retain frame: {reason}"
            ));
        }
    }
    if !retained.is_empty() {
        return Err(retained.join("\n"));
    }
    function.rows = frame.rows;
    function.slots = frame.types;
    Ok(owner)
}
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
    if primitive(&name).is_some()
        || matches!(name.as_str(), "_branch" | "_goto" | "_return")
        || library.offset(&format!("/lib/{name}.src"))?.is_some()
    {
        return Err(format!("{function}: {name} already belongs to a rwkernel"));
    }
    let mut kernel = Kernel {
        name,
        functions: Vec::new(),
        implementations: Vec::new(),
        ctimes: Vec::new(),
    };
    load(library, &mut kernel, path)?;
    Ok(kernel)
}
