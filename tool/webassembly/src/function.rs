use crate::{
    program::{scalar, state_path, Program, MOUNT},
    DOCUMENT, STEP,
};
use kvlanglayout::ast::{Expr, Func, Instruction, LitKind, Stmt, DEREF_OP};
use std::collections::HashMap;
use wasm_encoder::{BlockType, Function, Instruction as Operation, MemArg, ValType};

const VALUE: MemArg = MemArg { offset: 0, align: 0, memory_index: 0 };

#[derive(Clone, Copy)]
enum Binding {
    Local(u32, ValType),
    Value(i32, ValType, u32),
}

struct Compiler<'a> {
    program: &'a mut Program,
    variables: HashMap<String, Binding>,
    parameter_count: u32,
    locals: Vec<ValType>,
    instructions: Vec<Operation<'static>>,
    result: Option<u32>,
}

impl Compiler<'_> {
    fn local(&mut self, name: String, kind: ValType) -> Result<u32, String> {
        let index = self.parameter_count + self.locals.len() as u32;
        if self.variables.insert(name.clone(), Binding::Local(index, kind)).is_some() {
            return Err(format!("duplicate local {name}"));
        }
        self.locals.push(kind);
        Ok(index)
    }

    fn bind(&mut self, name: String, path: &str, kind: ValType) -> Result<(), String> {
        let index = self.program.string(path);
        let value = self.program.keys.get(path).ok_or_else(|| format!("{path} not initialized by {MOUNT}"))?;
        if value.kind != kind {
            return Err(format!("{path}: incompatible state type"));
        }
        self.variables.insert(name, Binding::Value(value.address, kind, index));
        Ok(())
    }

    fn written(&mut self, key: u32) {
        self.instructions.extend([Operation::GlobalGet(key), Operation::Call(0)]);
    }

    fn read(&mut self, name: &str) -> Result<ValType, String> {
        let binding = self.variables.get(name).ok_or_else(|| format!("unbound key {name}"))?;
        match *binding {
            Binding::Local(index, kind) => {
                self.instructions.push(Operation::LocalGet(index));
                Ok(kind)
            }
            Binding::Value(address, kind, _) => {
                self.instructions.push(Operation::I32Const(address));
                self.instructions.push(if kind == ValType::I64 {
                    Operation::I64Load(VALUE)
                } else {
                    Operation::I32Load8U(VALUE)
                });
                Ok(kind)
            }
        }
    }

    fn operand(&mut self, expression: &Expr, expected: ValType) -> Result<(), String> {
        if self.expression(expression)? != Some(expected) {
            return Err(format!("{expression}: expected {expected:?}"));
        }
        Ok(())
    }

    fn expression(&mut self, expression: &Expr) -> Result<Option<ValType>, String> {
        use Operation::*;
        let value = &expression.val;
        let (operation, kind) = match expression.lit {
            LitKind::LitBool => (I32Const(i32::from(value == "true")), ValType::I32),
            LitKind::LitInt => (I64Const(value.parse().map_err(|_| format!("invalid int64 {value}"))?), ValType::I64),
            LitKind::LitString | LitKind::LitRawString => (GlobalGet(self.program.string(value)), ValType::EXTERNREF),
            LitKind::LitNone if expression.is_leaf() => return self.read(value).map(Some),
            LitKind::LitNone if expression.op == DEREF_OP => {
                return self.read(&format!("*{}", expression.args[0].val)).map(Some)
            }
            LitKind::LitNone => return self.call(expression),
            _ => return Err(format!("unsupported browser literal {expression}")),
        };
        self.instructions.push(operation);
        Ok(Some(kind))
    }

    fn call(&mut self, expression: &Expr) -> Result<Option<ValType>, String> {
        use Operation::*;
        use ValType::{I32, I64};
        let name = expression.call_name();
        let arguments = expression.args.as_slice();
        if name == "browser/dom/_listen" {
            let handler = &arguments[2];
            if !matches!(handler.lit, LitKind::LitString | LitKind::LitRawString)
                || !self.program.events.contains(&handler.val)
            {
                return Err(format!("{name}: expected a declared page event handler, found {handler}"));
            }
        }
        if let Some(call) = self.program.calls.get(&name) {
            let (index, inputs, output) = (call.index, call.inputs.clone(), call.output);
            let mut arguments =
                arguments.iter().filter(|argument| argument.val != DOCUMENT || argument.lit != LitKind::LitNone);
            for expected in inputs {
                self.operand(arguments.next().ok_or("missing argument")?, expected)?;
            }
            if arguments.next().is_some() {
                return Err(format!("extra argument to {name}"));
            }
            self.instructions.push(Call(index));
            return Ok(output);
        }
        let (operation, result) = match (name.as_str(), arguments) {
            ("_not", [value]) => {
                self.operand(value, I32)?;
                (I32Eqz, I32)
            }
            ("_neg" | "_sub", [value]) => {
                self.instructions.push(I64Const(0));
                self.operand(value, I64)?;
                (I64Sub, I64)
            }
            (_, [left, right]) if matches!(expression.op.as_str(), "&&" | "||") => {
                self.operand(left, I32)?;
                self.instructions.push(If(BlockType::Result(I32)));
                if expression.op == "&&" {
                    self.operand(right, I32)?;
                } else {
                    self.instructions.push(I32Const(1));
                }
                self.instructions.push(Else);
                if expression.op == "||" {
                    self.operand(right, I32)?;
                } else {
                    self.instructions.push(I32Const(0));
                }
                (End, I32)
            }
            (operator, [left, right]) => {
                let kind = self.expression(left)?.ok_or("expected a value")?;
                self.operand(right, kind)?;
                match (operator, kind) {
                    ("_add", I64) => (I64Add, I64),
                    ("_sub", I64) => (I64Sub, I64),
                    ("_mul", I64) => (I64Mul, I64),
                    ("_div", I64) => (I64DivS, I64),
                    ("_mod", I64) => (I64RemS, I64),
                    ("_eq", I64) => (I64Eq, I32),
                    ("_neq", I64) => (I64Ne, I32),
                    ("_lt", I64) => (I64LtS, I32),
                    ("_gt", I64) => (I64GtS, I32),
                    ("_le", I64) => (I64LeS, I32),
                    ("_ge", I64) => (I64GeS, I32),
                    ("_and", I32) => (I32And, I32),
                    ("_or", I32) => (I32Or, I32),
                    ("_eq", I32) => (I32Eq, I32),
                    ("_neq", I32) => (I32Ne, I32),
                    _ => return Err(format!("unsupported browser operation {name} on {kind:?}")),
                }
            }
            _ => return Err(format!("unsupported browser operation {name}")),
        };
        self.instructions.push(operation);
        Ok(Some(result))
    }

    fn assign(&mut self, instruction: &Instruction) -> Result<(), String> {
        let ([name], [kind], Some(expression)) =
            (instruction.writes.as_slice(), instruction.write_types.as_slice(), &instruction.expr)
        else {
            return Err("expected one assignment".into());
        };
        if name == DOCUMENT {
            if self.expression(expression)?.is_some() {
                return Err(format!("expected a write to {DOCUMENT}"));
            }
            let key = self.program.string(DOCUMENT);
            self.written(key);
            return Ok(());
        }
        if !kind.is_empty() {
            self.local(name.clone(), scalar(kind)?)?;
        }
        match *self.variables.get(name).ok_or_else(|| format!("unbound output {name}"))? {
            Binding::Local(index, kind) => {
                self.operand(expression, kind)?;
                self.instructions.push(Operation::LocalSet(index));
            }
            Binding::Value(address, kind, key) => {
                self.instructions.push(Operation::I32Const(address));
                self.operand(expression, kind)?;
                self.instructions.push(if kind == ValType::I64 {
                    Operation::I64Store(VALUE)
                } else {
                    Operation::I32Store8(VALUE)
                });
                self.written(key);
            }
        }
        Ok(())
    }

    fn statements(&mut self, statements: &[Stmt]) -> Result<(), String> {
        for statement in statements {
            match statement {
                Stmt::Instruction(instruction) => self
                    .assign(instruction)
                    .map_err(|message| format!("{}:{}: {message}", instruction.pos.line, instruction.pos.col))?,
                Stmt::If(branch) => {
                    let condition = branch
                        .cond
                        .as_ref()
                        .and_then(|condition| condition.expr.as_ref())
                        .ok_or("missing condition")?;
                    self.operand(condition, ValType::I32)?;
                    self.instructions.push(Operation::If(BlockType::Empty));
                    let outer = self.variables.clone();
                    self.statements(&branch.then_)?;
                    self.variables.clone_from(&outer);
                    if !branch.else_.is_empty() {
                        self.instructions.push(Operation::Else);
                        self.statements(&branch.else_)?;
                        self.variables = outer;
                    }
                    self.instructions.push(Operation::End);
                }
                _ => return Err("expected assignments or if statements in a browser function".into()),
            }
        }
        Ok(())
    }
}

pub fn compile(program: &mut Program, name: &str, function: Func) -> Result<Function, String> {
    use Operation::*;
    let signature = function.sig;
    let mut compiler = Compiler {
        program,
        variables: HashMap::new(),
        parameter_count: signature.params.len() as u32,
        locals: Vec::new(),
        instructions: Vec::new(),
        result: None,
    };
    if name == MOUNT || compiler.program.events.iter().any(|event| event == name) {
        if let Some(step) = signature.params.first() {
            compiler.bind(format!("*{}", step.name), STEP, ValType::I64)?;
            let key = compiler.program.string(STEP);
            compiler.instructions.extend([I32Const(compiler.program.keys[STEP].address), LocalGet(0), I64Store(VALUE)]);
            compiler.written(key);
        }
        for (index, output) in signature.returns.iter().enumerate() {
            if output.name == DOCUMENT {
                continue;
            }
            let name = format!("{}{}", output.by_ref, output.name);
            compiler.bind(name, &state_path(output, index)?, scalar(&output.ty)?)?;
        }
    } else {
        for (index, input) in signature.params.iter().enumerate() {
            compiler.variables.insert(format!("*{}", input.name), Binding::Local(index as u32, scalar(&input.ty)?));
        }
        let output = &signature.returns[0];
        compiler.result = Some(compiler.local(format!("*{}", output.name), scalar(&output.ty)?)?);
    }
    compiler.statements(&function.body)?;
    if let Some(index) = compiler.result {
        compiler.instructions.push(LocalGet(index));
    }
    compiler.instructions.push(End);
    let mut result = Function::new_with_locals_types(compiler.locals);
    for operation in compiler.instructions {
        result.instruction(&operation);
    }
    Ok(result)
}
