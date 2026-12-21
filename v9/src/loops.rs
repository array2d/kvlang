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

pub(super) fn extract(library: &Library, path: &str, name: &str) -> Result<Vec<Kernel>, String> {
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
