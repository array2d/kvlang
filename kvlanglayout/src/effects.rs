use crate::{ast, code::Prepared, keytree, kvkind, lower};
use std::collections::{HashMap, VecDeque};

const READ: u8 = 1;
const WRITE: u8 = 2;
const BOTH: u8 = READ | WRITE;
const UNBOUND: u8 = u8::MAX;

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Effect {
    possible: u8,
    required: u8,
    reads_entry: bool,
}

const MARKERS: [(&str, Effect); 8] = [
    ("r", Effect::new(READ, 0)),
    ("R", Effect::new(READ, READ)),
    ("w", Effect::new(WRITE, 0)),
    ("W", Effect::new(WRITE, WRITE)),
    ("rw", Effect::new(BOTH, 0)),
    ("rW", Effect::new(BOTH, WRITE)),
    ("Rw", Effect::new(BOTH, READ)),
    ("RW", Effect::new(BOTH, BOTH)),
];

impl Effect {
    const fn new(possible: u8, required: u8) -> Self {
        Self { possible, required, reads_entry: possible & READ != 0 }
    }

    pub(crate) fn implicit(reading: bool) -> Self {
        if reading { Self::new(READ, 0) } else { Self::new(WRITE, WRITE) }
    }

    pub fn parse(marker: &str) -> Option<Self> {
        MARKERS.iter().find(|(name, _)| *name == marker).map(|entry| entry.1)
    }

    pub fn marker(self) -> &'static str {
        MARKERS.iter().find(|(_, effect)| effect.possible == self.possible && effect.required == self.required).unwrap().0
    }

    pub fn reads(self) -> bool { self.possible & READ != 0 }
    pub fn writes(self) -> bool { self.possible & WRITE != 0 }
    pub fn requires_read(self) -> bool { self.required & READ != 0 }
    pub fn requires_write(self) -> bool { self.required & WRITE != 0 }

    pub fn initializes(self) -> bool { self.requires_write() && !self.reads_entry }

    pub(crate) fn decode(flags: u8) -> Option<Self> {
        let read = if flags & kvkind::REQUIRED_READ != 0 { READ } else { 0 };
        let conditional = flags & kvkind::CONDITIONAL_WRITE != 0;
        if flags & kvkind::READ_WRITE != 0 {
            let mut effect = Self::new(BOTH, read | if conditional { 0 } else { WRITE });
            effect.reads_entry = flags & kvkind::WRITTEN_FIRST != kvkind::WRITTEN_FIRST;
            Some(effect)
        } else if conditional {
            Some(Self::new(WRITE, 0))
        } else if read != 0 {
            Some(Self::new(READ, READ))
        } else {
            None
        }
    }

    fn satisfies(self, contract: Self) -> bool {
        self.possible & !contract.possible == 0 && contract.required & !self.required == 0
    }
}

#[derive(PartialEq)]
struct Summary {
    parameters: Vec<Effect>,
    returns: bool,
}

struct Step {
    callee: Option<usize>,
    accesses: Vec<(usize, usize, Effect)>,
    successors: [Option<usize>; 2],
    unbound: Option<(usize, usize)>,
}

fn reachable(instruction: &ast::Instruction, edges: [Option<usize>; 2]) -> [Option<usize>; 2] {
    let Some(branch) = instruction.expr.as_ref().filter(|value| value.op == "branch") else { return edges };
    match branch.args[0].val.as_str() {
        "true" => [edges[0], None],
        "false" => [None, edges[1]],
        _ => edges,
    }
}

fn steps(unit: &Prepared, functions: &HashMap<String, usize>, signatures: &lower::SigTable) -> Vec<Step> {
    let signature = &unit.function.sig;
    let parameters: Vec<_> = signature.params.iter().chain(&signature.returns).collect();
    let mut slots = HashMap::new();
    for (index, parameter) in parameters.iter().enumerate() {
        let column = if index < signature.params.len() { -(index as i32 + 1) }
            else { (index + 1 - signature.params.len()) as i32 };
        slots.insert(format!("[0,{column}]"), index);
        if !parameter.name.is_empty() {
            slots.insert(parameter.name.clone(), index);
        }
    }
    let mut tests = HashMap::new();
    let mut assignments = HashMap::new();
    for destination in unit.sequence.iter().flat_map(|instruction| &instruction.writes) {
        *assignments.entry(destination).or_insert(0) += 1;
    }
    let mut result = Vec::with_capacity(unit.sequence.len());
    for (instruction, &successors) in unit.sequence.iter().zip(&unit.successors) {
        let (operation, reads) = instruction.flat();
        let call = instruction.expr.as_ref().map(|expression| crate::code::instruction_name(expression, &operation)).unwrap_or_default();
        let declared = signatures.get(&call);
        let mut step = Step { callee: functions.get(&call).copied(), accesses: Vec::new(), successors, unbound: None };
        let slot = |text: &str| slots.get(lower::parameter_base(text).trim_start_matches('*')).copied();
        let first = reads.first().map_or("", String::as_str);
        if operation == "branch" {
            step.successors = reachable(instruction, successors);
            step.unbound = tests.get(first).copied();
            if let Some((index, edge)) = step.unbound {
                if !parameters[index].optional { step.successors[edge] = None; }
            }
        }
        let mut alias = None;
        if let [destination] = instruction.writes.as_slice() {
            if assignments[destination] == 1 {
                let test = match operation.as_str() {
                    "isnullptr" => slot(first).map(|index| (index, 0)),
                    "!" => tests.get(first).map(|&(index, edge)| (index, 1 - edge)),
                    "=" => tests.get(first).copied(),
                    "kvlang/resolvekey" => {
                        alias = slot(first).map(|index| (destination.clone(), index));
                        None
                    }
                    _ => None,
                };
                if let Some(test) = test { tests.insert(destination.clone(), test); }
            }
        }
        for (reading, operands) in [(true, &reads), (false, &instruction.writes)] {
            for (index, operand) in operands.iter().enumerate() {
                if reading && match operation.as_str() {
                    "goto" | "isnullptr" | ast::ABSOLUTE_STACK_KEY_OP => true,
                    "branch" => index > 0,
                    "kvlang/resolvekey" => index == 0,
                    _ => false,
                } { continue; }
                let Some(parent) = slot(operand) else { continue };
                let child = if reading {
                    declared.filter(|signature| signature.dynamic()).map_or(index, |signature| index.min(signature.params.len() - 1))
                } else { declared.map_or(reads.len(), |sig| sig.params.len()) + index };
                let parameter = declared.and_then(|sig| if reading {
                    sig.params.get(index).or_else(|| sig.params.last().filter(|p| p.ty.ends_with("...")))
                } else { sig.returns.get(index) });
                let effect = match parameter.and_then(|parameter| parameter.effect) {
                    Some(effect) => effect,
                    None if reading && declared.is_none() && instruction.expr.as_ref().is_some_and(|expression|
                        expression.call_kind == ast::CallKind::Syntax
                    ) => Effect::new(READ, READ),
                    None => Effect::implicit(reading),
                };
                step.accesses.push((parent, child, effect));
            }
        }
        if let Some((name, index)) = alias { slots.insert(name, index); }
        result.push(step);
    }
    result
}

fn intersect(destination: &mut Option<Vec<u8>>, incoming: &[u8]) -> bool {
    let Some(current) = destination else {
        *destination = Some(incoming.to_vec());
        return true;
    };
    let mut changed = false;
    for (value, &other) in current.iter_mut().zip(incoming) {
        changed |= *value & other != *value;
        *value &= other;
    }
    changed
}

fn summarize(program: &[Step], count: usize, known: &[Summary]) -> Summary {
    let mut parameters = vec![Effect::default(); count];
    let mut before = vec![None; program.len()];
    before[0] = Some(vec![0; count]);
    let mut work = VecDeque::from([0]);
    let mut exits = None;
    while let Some(row) = work.pop_front() {
        let step = &program[row];
        let mut after = before[row].clone().unwrap();
        let callee = step.callee.map(|index| &known[index]);
        for &(slot, child, direct) in &step.accesses {
            if after[slot] == UNBOUND { continue; }
            let effect = callee.and_then(|summary| summary.parameters.get(child)).copied().unwrap_or(direct);
            parameters[slot].possible |= effect.possible;
            parameters[slot].reads_entry |= effect.reads_entry && after[slot] & WRITE == 0;
            after[slot] |= effect.required;
        }
        if callee.is_some_and(|summary| !summary.returns) { continue; }
        if step.successors == [None, None] { intersect(&mut exits, &after); }
        for (edge, destination) in step.successors.iter().enumerate() {
            let Some(next) = destination else { continue };
            let mut incoming = &after;
            let mut unbound;
            if let Some((index, missing)) = step.unbound {
                if after[index] == UNBOUND && edge != missing { continue; }
                if edge == missing {
                    unbound = after.clone();
                    unbound[index] = UNBOUND;
                    incoming = &unbound;
                }
            }
            if intersect(&mut before[*next], incoming) { work.push_back(*next); }
        }
    }
    let returns = exits.is_some();
    if let Some(required) = exits {
        for (effect, required) in parameters.iter_mut().zip(required) {
            if required != UNBOUND { effect.required = required & effect.possible; }
        }
    }
    Summary { parameters, returns }
}

pub(crate) fn check_initializers(
    sequence: &[ast::Instruction], outputs: &[Vec<String>], successors: &[[Option<usize>; 2]], signatures: &lower::SigTable,
) -> Result<(), String> {
    let mut existing = std::collections::BTreeMap::new();
    for (row, instruction) in sequence.iter().enumerate() {
        let Some(expression) = instruction.expr.as_ref() else { continue };
        let Some(signature) = lower::sig_lookup(signatures, expression) else { continue };
        let nested = instruction.binding == ast::WriteBinding::Implicit && expression.explicit_call();
        for ((name, kind), parameter) in instruction.writes.iter().zip(&outputs[row]).zip(&signature.returns) {
            let Some(effect) = parameter.effect else { continue };
            let scalar = crate::langtype::is_scalar(kind);
            if nested && (!effect.initializes() || effect.reads() && !scalar) {
                return Err(format!("{}:{}: {} 的 {} 写参不能独立产生值，请先绑定已有键再使用结果",
                    instruction.pos.line, instruction.pos.col, expression.call_name(), effect.marker()));
            }
            if !effect.initializes() && scalar && name != "_" && lower::slot_is_plain_name(name) && !name.ends_with('/') {
                existing.entry(name).or_insert_with(HashMap::new).insert(row, effect);
            }
        }
    }
    for (name, uses) in existing {
        let mut visited = vec![false; sequence.len()];
        let mut pending = vec![0];
        while let Some(row) = pending.pop() {
            if std::mem::replace(&mut visited[row], true) { continue; }
            let instruction = &sequence[row];
            if let Some(effect) = uses.get(&row) {
                let reason = if effect.requires_write() { "首次写入前可能读取旧值" } else { "正常返回时不保证写入" };
                return Err(format!("{}:{}: {} 的 {} 写参不能初始化局部标量 {name}，{reason}",
                    instruction.pos.line, instruction.pos.col, instruction.expr.as_ref().unwrap().call_name(), effect.marker()));
            }
            if !instruction.writes.contains(name) { pending.extend(reachable(instruction, successors[row]).into_iter().flatten()); }
        }
    }
    Ok(())
}

pub(crate) fn infer(units: &mut [Prepared], signatures: &mut lower::SigTable) -> Result<(), String> {
    let names: Vec<_> = units.iter().map(|unit| keytree::qualified_name(&unit.function.pkg, &unit.function.sig.name)).collect();
    let functions = names.iter().cloned().enumerate().map(|(index, name)| (name, index)).collect();
    let programs: Vec<_> = units.iter().map(|unit| steps(unit, &functions, signatures)).collect();
    let mut callers = vec![Vec::new(); units.len()];
    let mut known = Vec::new();
    for (index, program) in programs.iter().enumerate() {
        let signature = &units[index].function.sig;
        known.push(Summary { parameters: vec![Effect::default(); signature.params.len() + signature.returns.len()], returns: false });
        for callee in program.iter().filter_map(|step| step.callee) {
            callers[callee].push(index);
        }
    }
    let mut work: VecDeque<_> = (0..units.len()).collect();
    let mut queued = vec![true; units.len()];
    while let Some(index) = work.pop_front() {
        queued[index] = false;
        let summary = summarize(&programs[index], known[index].parameters.len(), &known);
        if summary != known[index] {
            known[index] = summary;
            for &caller in &callers[index] {
                if !queued[caller] { work.push_back(caller); queued[caller] = true; }
            }
        }
    }
    for ((unit, name), summary) in units.iter_mut().zip(names).zip(known) {
        let signature = &mut unit.function.sig;
        let inputs = signature.params.len();
        for (index, (parameter, mut effect)) in signature.params.iter_mut().chain(&mut signature.returns).zip(summary.parameters).enumerate() {
            let reading = index < inputs;
            if reading && effect.writes() { return Err(format!("{name}: 读参 {} 不能写入", parameter.name)); }
            effect.possible |= if reading { READ } else { WRITE };
            if let Some(contract) = parameter.effect {
                if !effect.satisfies(contract) {
                    return Err(format!("{name}: 参数 {} 声明 {}，推导为 {}", parameter.name, contract.marker(), effect.marker()));
                }
            }
            parameter.effect = Some(effect);
        }
        signatures.insert(name, signature.clone());
    }
    Ok(())
}
