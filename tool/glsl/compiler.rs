use crate::expression::{operand, operation, shader_type, Value};
use crate::intrinsics::{MATRIX, POSITION, VECTOR};
use kvlanglayout::ast::{
    CallKind, Expr, Func, FuncSig, Instruction, LitKind, Param, PathScope, Stmt, WhileStmt, DEREF_OP,
};
use kvlanglayout::{code, Kv};
use std::collections::{HashMap, HashSet};

type Bindings = HashMap<String, Value>;

#[derive(Clone, Copy, PartialEq)]
enum Stage {
    Vertex,
    Fragment,
}

struct Compiler<'a> {
    library: &'a Kv,
    stage: Stage,
    active: HashSet<String>,
    helpers: HashMap<String, (String, FuncSig)>,
    source: String,
}

fn function(library: &Kv, name: &str) -> Result<Func, String> {
    let function = code::checked_function(library, name)?;
    if function.architecture != "gpu" {
        return Err(format!("/lib/{name}: portable shaders require on gpu"));
    }
    let signature = &function.sig;
    for parameter in signature.params.iter().chain(&signature.returns) {
        if parameter.by_ref != "*"
            || parameter.optional
            || parameter.scope != PathScope::Value
            || parameter.fixed_path().is_some()
        {
            return Err(format!("/lib/{name}: expected a required *T parameter for #{}", parameter.name));
        }
        shader_type(&parameter.ty)?;
    }
    for parameter in &signature.returns {
        if !parameter.effect.is_some_and(|effect| effect.requires_write() && !effect.reads()) {
            return Err(format!("/lib/{name}: shader output #{} must have effect W", parameter.name));
        }
    }
    Ok(function)
}

fn identifier(prefix: &str, index: usize, name: &str) -> String {
    let mut symbol = format!("{prefix}{index}");
    for part in name.split(|letter: char| !letter.is_ascii_alphanumeric()).filter(|word| !word.is_empty()) {
        symbol.push('_');
        symbol.push_str(part);
    }
    symbol
}

fn counter_range<'a>(start: &'a Instruction, repeat: &'a WhileStmt) -> Option<(&'a str, i32, i32, &'a [Stmt])> {
    let ([key], Some(initial)) = (start.writes.as_slice(), start.expr.as_ref()) else {
        return None;
    };
    let condition = repeat.cond.as_ref()?.expr.as_ref()?;
    let [body @ .., Stmt::Instruction(step)] = repeat.body.as_slice() else {
        return None;
    };
    let addition = step.expr.as_ref()?;
    let ([current, limit], [counter, delta]) = (condition.args.as_slice(), addition.args.as_slice()) else {
        return None;
    };
    if condition.call_name() != "_lt"
        || addition.call_name() != "_add"
        || start.writes != step.writes
        || [current, counter].iter().any(|term| !term.is_leaf() || term.lit != LitKind::LitNone || term.val != *key)
        || [initial, limit, delta].iter().any(|term| term.lit != LitKind::LitInt)
        || delta.val != "1"
    {
        return None;
    }
    Some((key, initial.val.parse().ok()?, limit.val.parse().ok()?, body))
}

fn bind(bindings: &mut Bindings, parameter: &Param, variable: &str) {
    bindings.insert(format!("*{}", parameter.name), Value::new(&parameter.ty, variable));
}

fn entry(library: &Kv, path: &str) -> Result<Func, String> {
    let name = path.strip_prefix("/lib/").ok_or("expected a /lib/ function path")?;
    function(library, name)
}

pub fn program(library: &Kv, vertex: &str, fragment: &str) -> Result<[String; 2], String> {
    let first = entry(library, vertex)?;
    let second = entry(library, fragment)?;
    let [attributes @ .., matrix] = first.sig.params.as_slice() else {
        return Err(format!("{vertex}: missing vertex attributes and transform"));
    };
    if attributes.is_empty() || attributes.iter().any(|p| p.ty != VECTOR) || matrix.ty != MATRIX {
        return Err(format!("{vertex}: expected [3]float32 attributes followed by a [4,4]float32 transform"));
    }
    let [position, outputs @ ..] = first.sig.returns.as_slice() else {
        return Err(format!("{vertex}: missing clip position"));
    };
    let [pixel] = second.sig.returns.as_slice() else {
        return Err(format!("{fragment}: expected a single color output"));
    };
    if pixel.ty != POSITION || position.ty != POSITION {
        return Err("clip position and fragment color must both be [4]float32".into());
    }
    let inputs = &second.sig.params;
    if outputs.len() != inputs.len() {
        return Err(format!("{vertex} supplies {} varyings but {fragment} reads {}", outputs.len(), inputs.len()));
    }
    let mut vertex_source = Compiler::new(library, Stage::Vertex);
    let mut fragment_source = Compiler::new(library, Stage::Fragment);
    let mut vertex_names = Bindings::new();
    let mut fragment_names = Bindings::new();
    for (index, parameter) in attributes.iter().enumerate() {
        let name = identifier("mesh", index, &parameter.name);
        vertex_source.source += &format!("layout(location = {index}) in vec3 {name};\n");
        bind(&mut vertex_names, parameter, &name);
    }
    vertex_source.source += "uniform mat4 transform;\n";
    bind(&mut vertex_names, matrix, "transform");
    bind(&mut vertex_names, position, "gl_Position");
    for (index, (output, input)) in outputs.iter().zip(inputs).enumerate() {
        if output.ty != input.ty || matches!(input.ty.as_str(), "bool" | MATRIX) {
            return Err(format!(
                "varying {}: incompatible {vertex} {} and {fragment} {}",
                index + 1,
                output.ty,
                input.ty
            ));
        }
        let declaration = format!("{} pass{index};\n", shader_type(&input.ty)?);
        vertex_source.source += &format!("out {declaration}");
        fragment_source.source += &format!("in {declaration}");
        bind(&mut vertex_names, output, &format!("pass{index}"));
        bind(&mut fragment_names, input, &format!("pass{index}"));
    }
    fragment_source.source += "layout(location = 0) out vec4 pixel;\n";
    bind(&mut fragment_names, pixel, "pixel");
    Ok([vertex_source.main(vertex, &first, vertex_names)?, fragment_source.main(fragment, &second, fragment_names)?])
}

impl<'a> Compiler<'a> {
    fn new(library: &'a Kv, stage: Stage) -> Self {
        Self { library, stage, active: HashSet::new(), helpers: HashMap::new(), source: "#version 330 core\n".into() }
    }

    fn main(mut self, path: &str, entry: &Func, bindings: Bindings) -> Result<String, String> {
        self.active.insert(path.trim_start_matches("/lib/").into());
        let body = self.block(&entry.body, bindings, "    ").map_err(|error| format!("{path}/.src:{error}"))?;
        self.source += &format!("\nvoid main() {{\n{body}}}\n");
        Ok(self.source)
    }

    fn helper(&mut self, name: &str) -> Result<(), String> {
        if self.helpers.contains_key(name) {
            return Ok(());
        }
        if !self.active.insert(name.into()) {
            return Err(format!("recursive shader call /lib/{name}"));
        }
        let function = function(self.library, name)?;
        let [output] = function.sig.returns.as_slice() else {
            return Err(format!("/lib/{name}: expected a single shader result"));
        };
        let mut bindings = Bindings::new();
        let mut parameters = Vec::new();
        for (index, input) in function.sig.params.iter().enumerate() {
            let argument = identifier("argument", index, &input.name);
            parameters.push(format!("{} {argument}", shader_type(&input.ty)?));
            bind(&mut bindings, input, &argument);
        }
        bind(&mut bindings, output, "result");
        let body = self.block(&function.body, bindings, "    ").map_err(|error| format!("/lib/{name}/.src:{error}"))?;
        let symbol = identifier("function", self.helpers.len(), name);
        let result = shader_type(&output.ty)?;
        self.source += &format!(
            "\n{result} {symbol}({}) {{\n    {result} result;\n{body}    return result;\n}}\n",
            parameters.join(", ")
        );
        self.active.remove(name);
        self.helpers.insert(name.into(), (symbol, function.sig));
        Ok(())
    }

    fn expression(&mut self, expression: &Expr, bindings: &Bindings) -> Result<Value, String> {
        if expression.is_leaf() || expression.op == DEREF_OP {
            return operand(expression, bindings);
        }
        let name = expression.call_name();
        if name == "ndarray/_at" {
            let (array, indices) = expression.args.split_first().ok_or("missing array")?;
            return self.expression(array, bindings)?.element(indices);
        }
        let arguments =
            expression.args.iter().map(|arg| self.expression(arg, bindings)).collect::<Result<Vec<_>, _>>()?;
        if expression.call_kind == CallKind::Rwfunc {
            self.helper(&name)?;
            let (symbol, signature) = &self.helpers[&name];
            if !arguments.iter().map(|arg| &arg.kind).eq(signature.params.iter().map(|p| &p.ty)) {
                return Err(format!("argument types do not match /lib/{name}"));
            }
            return Ok(Value::call(&signature.returns[0].ty, symbol, &arguments));
        }
        operation(self.library, &name, &arguments, self.stage == Stage::Fragment)
    }

    fn instruction(&mut self, step: &Instruction, bindings: &mut Bindings) -> Result<String, String> {
        let ([key], [declaration], Some(expression)) =
            (step.writes.as_slice(), step.write_types.as_slice(), &step.expr)
        else {
            return Err("expected a single shader assignment".into());
        };
        let value = self.expression(expression, bindings)?;
        let mut prefix = String::new();
        if !declaration.is_empty() {
            prefix = format!("{} ", shader_type(declaration)?);
            let variable = Value::new(declaration, &identifier("local", bindings.len(), key));
            if bindings.insert(key.clone(), variable).is_some() {
                return Err(format!("duplicate shader binding {key}"));
            }
        }
        let target = bindings.get(key).ok_or_else(|| format!("unknown shader target {key}"))?;
        if target.kind == "int64" {
            return Err(format!("cannot assign to loop counter {key}"));
        }
        if target.kind != value.kind {
            return Err(format!("{key} expects {}, got {}", target.kind, value.kind));
        }
        Ok(format!("{prefix}{} = {};", target.source, value.source))
    }

    fn block(&mut self, statements: &[Stmt], mut bindings: Bindings, indent: &str) -> Result<String, String> {
        let mut source = String::new();
        let mut remaining = statements.iter();
        while let Some(statement) = remaining.next() {
            match statement {
                Stmt::Instruction(start) if start.write_types == ["int64"] => {
                    let error =
                        format!("{}: int64 requires a constant signed 32-bit range and unit increment", start.pos.line);
                    let Some(Stmt::While(repeat)) = remaining.next() else {
                        return Err(error);
                    };
                    let (key, first, limit, body) = counter_range(start, repeat).ok_or(error)?;
                    let index = identifier("local", bindings.len(), key);
                    bindings.insert(key.into(), Value::new("int64", &index));
                    let loop_body = self.block(body, bindings.clone(), &format!("{indent}    "))?;
                    source += &format!(
                        "{indent}int {index} = {first};
{indent}for (; {index} < {limit}; ++{index}) {{
{loop_body}{indent}}}
"
                    );
                }
                Stmt::Instruction(step) => {
                    let line = self.instruction(step, &mut bindings).map_err(|e| format!("{}: {e}", step.pos.line))?;
                    source += &format!("{indent}{line}\n");
                }
                _ => return Err(format!("unsupported GLSL control flow: {}", statement.first_line())),
            }
        }
        Ok(source)
    }
}
