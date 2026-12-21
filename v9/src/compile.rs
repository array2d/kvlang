use crate::Library;
use std::collections::{BTreeMap, HashMap};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Scalar {
    Integer = 1,
    Boolean = 2,
    Float = 4,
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
    pub inputs: Vec<Scalar>,
    pub unions: Vec<bool>,
    pub kind: Scalar,
    pub source: String,
}

pub struct LoopBindings {
    pub entry: usize,
    pub exit: usize,
    pub coordinates: Vec<(usize, i32)>,
}

pub struct Kernel {
    pub loop_bindings: Option<LoopBindings>,
    pub name: String,
    pub functions: Vec<Function>,
    pub implementations: Vec<Implementation>,
    pub ctimes: Vec<(String, i64)>,
}

fn parameter(library: &Library, base: &str, column: i32) -> Result<String, String> {
    let key = format!("{base}/[0,{column}]");
    let (kind, body) = library.read(&key)?;
    if kind != "def langtype" {
        return Err(format!("{key}: expected def langtype"));
    }
    String::from_utf8(body).map_err(|error| error.to_string())
}

fn match_inputs(library: &Library, base: &str, inputs: &[Scalar]) -> Result<Vec<bool>, String> {
    let (kind, body) = library.read(base)?;
    let [low, high] = (inputs.len() as u16).to_le_bytes();
    if kind != "def rwkernel" || body != [low, high, 1, 0, 0] {
        return Err(format!("{base}: expected fixed scalar signature"));
    }
    inputs
        .iter()
        .enumerate()
        .map(|(index, actual)| {
            let declared = parameter(library, base, -(index as i32) - 1)?;
            if !declared
                .split('|')
                .any(|member| scalar(member) == Ok(*actual))
            {
                return Err(format!(
                    "{base}: parameter {} expected {declared}, got {actual:?}",
                    index + 1
                ));
            }
            Ok(declared.contains('|'))
        })
        .collect()
}

fn implementation(
    library: &Library,
    kernel: &mut Kernel,
    name: &str,
    inputs: &[Scalar],
) -> Result<usize, String> {
    if let Some(index) = kernel
        .implementations
        .iter()
        .position(|entry| entry.name == name && entry.inputs == inputs)
    {
        return Ok(index);
    }
    let base = format!("/lib/{name}");
    let dependency = format!("{name}/.implementation/c");
    let ctime = library.ctime(&dependency)?;
    let target = library.text(&format!("/lib/{dependency}/target"))?;
    if target != "compute" {
        return Err(format!("{name} requires {target} execution"));
    }
    let unions = match_inputs(library, &base, inputs)?;
    let kind = scalar(&parameter(library, &base, 1)?)?;
    let compiler = library.text(&format!("/lib/{dependency}/compiler"))?;
    if compiler != "clang" {
        return Err(format!("cannot fuse C with {compiler}"));
    }
    let mut source = library.text(&format!("{base}.src"))?;
    const HEADER: &str = "#include \"rwkernel_argument.h\"";
    if source.lines().any(|line| line.trim() == HEADER) {
        let header = library.text(&format!("/lib/{dependency}/rwkernel_argument.h"))?;
        source = source.replace(HEADER, &header.replace("#pragma once", ""));
    }
    let index = kernel.implementations.len();
    kernel.implementations.push(Implementation {
        name: name.to_owned(),
        inputs: inputs.to_vec(),
        unions,
        kind,
        source,
    });
    if !kernel.ctimes.iter().any(|(name, _)| name == &dependency) {
        kernel.ctimes.push((dependency, ctime));
    }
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
    let mut reads = (1..=count)
        .map(|index| frame.read(library, &slot(-(index as i32)), inputs, outputs))
        .collect::<Result<Vec<_>, _>>()?;
    let mut types = reads
        .iter()
        .map(|value| match *value {
            Value::Constant(_, ty) => ty,
            Value::Slot(index) => frame.types[index],
        })
        .collect::<Vec<_>>();
    let (operation, expected, output) = match (kind.as_str(), target, count, results) {
        ("rwkernel", "_return", 0, 0) => {
            return Ok(Instruction {
                operation: Return,
                reads: function.results().map(Value::Slot).collect(),
                writes: vec![],
            })
        }
        ("rwkernel", "_goto", 1, 0) | ("rwkernel", "_branch", 3, 0) => {
            let destination = |i: usize| match reads[i] {
                Value::Constant(n, Integer) if n > 0 && n <= i32::MAX as i64 => Ok(n as usize),
                _ => Err("invalid branch target".to_owned()),
            };
            if count == 1 {
                return Ok(Instruction {
                    operation: Jump(destination(0)?),
                    reads: vec![],
                    writes: vec![],
                });
            }
            let branch = Branch(destination(1)?, destination(2)?);
            reads.truncate(1);
            types.truncate(1);
            (branch, vec![Boolean], vec![])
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
        ("rwkernel", name, 1.., 1)
            if primitive(name).is_some()
                && !(matches!(name, "_eq" | "_neq") && count == 2 && types[0] != types[1]) =>
        {
            let (operation, arity) = primitive(name).unwrap();
            if arity != count {
                return Err(unsupported());
            }
            let input = match name {
                "_copy" | "_eq" | "_neq" => types[0],
                "_and" | "_or" | "_not" => Boolean,
                _ => Integer,
            };
            if input == Float && name != "_copy" {
                return Err(unsupported());
            }

            let result = if operation.starts_with("icmp") {
                Boolean
            } else {
                input
            };
            let base = format!("/lib/{name}");
            if library.offset(&base)?.is_some() {
                match_inputs(library, &base, &types)?;
                let output = parameter(library, &base, 1)?;
                if !output.split('|').any(|ty| scalar(ty) == Ok(result)) {
                    return Err(format!(
                        "{base}: primitive result {result:?} violates {output}"
                    ));
                }
            }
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
            let index = implementation(library, kernel, name, &types)
                .map_err(|reason| format!("{}: {reason}", unsupported()))?;
            let ty = kernel.implementations[index].kind;
            (Source(index), types.clone(), vec![ty])
        }
        _ => return Err(unsupported()),
    };
    if types != expected {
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
    let parameters = format!("{path}/.param");
    let slots = (1..=inputs)
        .map(|i| -(i as i32))
        .chain(1..=outputs as i32)
        .map(|column| scalar(&parameter(library, &parameters, column)?))
        .collect::<Result<Vec<_>, _>>()?;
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
pub fn lower(library: &Library, function: &str) -> Result<Vec<Kernel>, String> {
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
        loop_bindings: None,
        name,
        functions: Vec::new(),
        implementations: Vec::new(),
        ctimes: Vec::new(),
    };
    match load(library, &mut kernel, path) {
        Ok(_) => Ok(vec![kernel]),
        Err(reason) => {
            let regions = loops::extract(library, path, &kernel.name)?;
            if regions.is_empty() {
                return Err(reason);
            }
            Ok(regions)
        }
    }
}

mod loops {
    use super::*;
    use std::collections::{BTreeSet, HashSet};

    struct Row {
        next: Vec<usize>,
        primitive: bool,
        operands: Vec<(i32, String, Option<Scalar>)>,
    }

    type Graph = BTreeMap<usize, Row>;

    fn graph(library: &Library, path: &str) -> Result<Graph, String> {
        let mut graph = Graph::new();
        let mut pending = vec![1];
        while let Some(row) = pending.pop() {
            if graph.contains_key(&row) {
                continue;
            }
            let key = |column: i32| format!("/lib/{path}/.text/[{row},{column}]");
            let (kind, body) = library.read(&key(0))?;
            if body.len() < 5 || !matches!(kind.as_str(), "rwfunc" | "rwkernel") {
                return Err(format!("{}: invalid instruction", key(0)));
            }
            let target = str::from_utf8(&body[5..]).map_err(|error| error.to_string())?;
            let reads = u16::from_le_bytes([body[0], body[1]]) as i32;
            let writes = u16::from_le_bytes([body[2], body[3]]) as i32;
            let destination = |column| -> Result<usize, String> {
                let (kind, bytes) = library.read(&key(column))?;
                let index = i64::from_le_bytes(bytes.try_into().map_err(|_| "invalid branch")?);
                if kind != "int64" || !(1..=i32::MAX as i64).contains(&index) {
                    return Err(format!("{}: invalid jump", key(column)));
                }
                Ok(index as usize)
            };
            let next = match (kind.as_str(), target) {
                ("rwkernel", "_goto") => vec![destination(-1)?],
                ("rwkernel", "_branch") => vec![destination(-2)?, destination(-3)?],
                ("rwkernel", "_return") => vec![],
                _ => vec![row + 1],
            };
            let mut pure = kind == "rwkernel"
                && body[4] == 0
                && (primitive(target).is_some() || matches!(target, "_goto" | "_branch"));
            let mut operands = Vec::new();
            for column in (-reads..0).chain(1..=writes) {
                let (kind, bytes) = library.read(&key(column))?;
                if kind != "rwkernel" {
                    pure &= column < 0 && scalar(&kind).is_ok();
                    continue;
                }
                let Some(text) = bytes.strip_prefix(&[0; 5]) else {
                    return Err(format!("{}: invalid reference", key(column)));
                };
                let text = str::from_utf8(text).map_err(|error| error.to_string())?;
                let (name, annotation) = text.split_once('\0').unwrap_or((text, ""));
                let ty = scalar(annotation).ok();
                let local = !name.is_empty()
                    && name != "_"
                    && name.chars().all(|c| c.is_alphanumeric() || c == '_');
                pure &= ty.is_some() && (local || column < 0 && name.starts_with("*[0,-"));
                operands.push((column, name.to_owned(), ty));
            }
            pending.extend_from_slice(&next);
            graph.insert(
                row,
                Row {
                    next,
                    primitive: pure,
                    operands,
                },
            );
        }
        Ok(graph)
    }

    fn live_inputs(graph: &Graph) -> BTreeMap<usize, BTreeSet<&str>> {
        let mut live: BTreeMap<_, _> = graph.keys().map(|&row| (row, BTreeSet::new())).collect();
        loop {
            let mut changed = false;
            for (&row, step) in graph.iter().rev() {
                let mut names: BTreeSet<&str> = step
                    .next
                    .iter()
                    .flat_map(|next| live[next].iter().copied())
                    .collect();
                for (column, name, _) in step.operands.iter().rev() {
                    if *column > 0 {
                        names.remove(name.as_str());
                    } else {
                        names.insert(name);
                    }
                }
                if live[&row] != names {
                    live.insert(row, names);
                    changed = true;
                }
            }
            if !changed {
                return live;
            }
        }
    }

    fn initialized(graph: &Graph, entry: usize, variable: &str) -> bool {
        if variable.starts_with("*[0,-") {
            return true;
        }
        let mut pending = vec![1];
        let mut visited = HashSet::new();
        while let Some(row) = pending.pop() {
            if row == entry {
                return false;
            }
            let step = &graph[&row];
            if visited.insert(row)
                && !step
                    .operands
                    .iter()
                    .any(|(column, name, _)| *column > 0 && name == variable)
            {
                pending.extend_from_slice(&step.next);
            }
        }
        true
    }

    fn region(graph: &Graph, entry: usize) -> Option<(usize, BTreeSet<usize>)> {
        let mut condition = entry;
        while graph[&condition].next.as_slice() == [condition + 1] {
            condition += 1;
        }
        let &[_, exit] = graph[&condition].next.as_slice() else {
            return None;
        };
        let mut rows = BTreeSet::new();
        let mut pending = vec![entry];
        let mut back_edge = false;
        while let Some(row) = pending.pop() {
            if row == exit || !rows.insert(row) {
                continue;
            }
            let step = &graph[&row];
            if row < entry || !step.primitive {
                return None;
            }
            back_edge |= step.next.contains(&entry);
            pending.extend_from_slice(&step.next);
        }
        if !back_edge
            || graph.iter().any(|(row, step)| {
                !rows.contains(row)
                    && step
                        .next
                        .iter()
                        .any(|next| *next != entry && rows.contains(next))
            })
        {
            return None;
        }
        Some((exit, rows))
    }

    pub(super) fn extract(
        library: &Library,
        path: &str,
        name: &str,
    ) -> Result<Vec<Kernel>, String> {
        let ctime = library.ctime(path)?;
        let graph = graph(library, path)?;
        let headers: BTreeSet<_> = graph
            .iter()
            .flat_map(|(&row, step)| step.next.iter().copied().filter(move |&next| next < row))
            .collect();
        if headers.is_empty() {
            return Ok(vec![]);
        }
        let live = live_inputs(&graph);
        let mut covered = HashSet::new();
        let mut kernels = Vec::new();
        for entry in headers {
            if covered.contains(&entry) {
                continue;
            }
            let Some((exit, rows)) = region(&graph, entry) else {
                continue;
            };
            let mut variables = BTreeMap::new();
            let mut destinations = BTreeMap::new();
            for &row in &rows {
                for &(column, ref variable, ty) in &graph[&row].operands {
                    let variable = variable.as_str();
                    let ty = ty.expect("scalar loop operand");
                    let first = variables.entry(variable).or_insert((ty, (row, column)));
                    if first.0 != ty {
                        return Err(format!("{path}: inconsistent type for {variable}"));
                    }
                    if column > 0 {
                        destinations.insert(variable, (row, column));
                    }
                }
            }
            let inputs: Vec<_> = variables
                .keys()
                .copied()
                .filter(|v| live[&entry].contains(v))
                .collect();
            let outputs: Vec<_> = destinations
                .keys()
                .copied()
                .filter(|v| live[&exit].contains(v))
                .collect();
            if outputs.is_empty()
                || !inputs
                    .iter()
                    .all(|variable| initialized(&graph, entry, variable))
            {
                continue;
            }
            let coordinates = inputs
                .iter()
                .map(|v| variables[v].1)
                .chain(outputs.iter().map(|v| destinations[v]))
                .collect();
            let mut function = Function {
                name: path.to_owned(),
                inputs: inputs.len(),
                outputs: outputs.len(),
                slots: inputs
                    .iter()
                    .chain(&outputs)
                    .map(|v| variables[v].0)
                    .collect(),
                rows: BTreeMap::new(),
            };
            let mut frame = Frame::default();
            for (&variable, &(ty, _)) in &variables {
                frame
                    .names
                    .insert(variable.to_owned(), function.slots.len());
                function.slots.push(ty);
            }
            frame.types = function.slots.clone();
            for (input, &variable) in inputs.iter().enumerate() {
                function.rows.insert(
                    input + 1,
                    Instruction {
                        operation: Operation::Copy,
                        reads: vec![Value::Slot(input)],
                        writes: vec![frame.names[variable]],
                    },
                );
            }
            let base = inputs.len() + 1;
            function.rows.insert(
                base,
                Instruction {
                    operation: Operation::Jump(base + entry),
                    reads: vec![],
                    writes: vec![],
                },
            );
            function.rows.insert(
                base + exit,
                Instruction {
                    operation: Operation::Return,
                    reads: outputs
                        .iter()
                        .map(|&v| Value::Slot(frame.names[v]))
                        .collect(),
                    writes: vec![],
                },
            );
            let mut kernel = Kernel {
                name: format!("{name}.loop.{entry}"),
                functions: vec![function],
                implementations: Vec::new(),
                ctimes: vec![(path.to_owned(), ctime)],
                loop_bindings: Some(LoopBindings {
                    entry,
                    exit,
                    coordinates,
                }),
            };
            for &row in &rows {
                let mut step = instruction(library, &mut kernel, 0, &mut frame, row)
                    .map_err(|error| format!("/lib/{path}/.text/[{row},0]: {error}"))?;
                match &mut step.operation {
                    Operation::Jump(to) => *to += base,
                    Operation::Branch(yes, no) => {
                        *yes += base;
                        *no += base;
                    }
                    Operation::Copy | Operation::Binary(_) => {}
                    _ => return Err(format!("{path}: unexpected loop operation")),
                }
                kernel.functions[0].rows.insert(base + row, step);
            }
            covered.extend(rows);
            kernels.push(kernel);
        }
        Ok(kernels)
    }
}
