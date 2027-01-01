use crate::intrinsics::{MATRIX, OPERATIONS, POSITION, SCALAR, VECTOR};
use kvlanglayout::{
    ast::{Expr, LitKind, DEREF_OP},
    Kv,
};
use std::collections::HashMap;

const PAIR: &str = "[2]float32";

pub fn shader_type(kind: &str) -> Result<&'static str, String> {
    match kind {
        "bool" => Ok("bool"),
        SCALAR => Ok("float"),
        PAIR => Ok("vec2"),
        VECTOR => Ok("vec3"),
        POSITION => Ok("vec4"),
        MATRIX => Ok("mat4"),
        _ => Err(format!("unsupported GLSL type {kind}")),
    }
}

#[derive(Clone)]
pub struct Value {
    pub kind: String,
    pub source: String,
}

impl Value {
    pub fn new(kind: &str, source: &str) -> Self {
        Self { kind: kind.to_owned(), source: source.to_owned() }
    }

    pub fn call(kind: &str, symbol: &str, arguments: &[Value]) -> Self {
        let source = match (symbol, arguments) {
            ("-", [value]) => format!("(-{})", value.source),
            ("+" | "-" | "*" | "/" | "<" | "<=" | ">" | ">=" | "==" | "!=", [left, right]) => {
                format!("({} {symbol} {})", left.source, right.source)
            }
            _ => {
                format!("{symbol}({})", arguments.iter().map(|arg| arg.source.as_str()).collect::<Vec<_>>().join(", "))
            }
        };
        Self { kind: kind.into(), source }
    }

    pub fn element(self, indices: &[Expr]) -> Result<Self, String> {
        let extent = match (self.kind.as_str(), indices.len()) {
            (PAIR, 1) => 2,
            (VECTOR, 1) => 3,
            (POSITION, 1) | (MATRIX, 2) => 4,
            _ => return Err(format!("invalid indexing of {}", self.kind)),
        };
        let mut source = self.source;
        for index in indices.iter().rev() {
            if index.lit != LitKind::LitInt {
                return Err("GLSL array index must be constant".into());
            }
            let value = index.val.parse::<usize>().map_err(|_| "invalid array index")?;
            if value >= extent {
                return Err(format!("index {value} out of range for {}", self.kind));
            }
            source += &format!("[{value}]");
        }
        Ok(Self { kind: SCALAR.into(), source })
    }
}

pub fn operand(expression: &Expr, bindings: &HashMap<String, Value>) -> Result<Value, String> {
    let key = match (expression.op.as_str(), &expression.lit) {
        ("", LitKind::LitBool) => return Ok(Value::new("bool", &expression.val)),
        ("", LitKind::LitFloat) => {
            let value = expression.val.parse::<f32>().map_err(|_| "invalid float32 literal")?;
            if !value.is_finite() {
                return Err("expected a finite float32".into());
            }
            return Ok(Value::new(SCALAR, &format!("{value:?}")));
        }
        ("", LitKind::LitNone) => expression.val.clone(),
        (DEREF_OP, _) => {
            let [parameter] = expression.args.as_slice() else {
                return Err("expected one parameter".into());
            };
            format!("*{}", parameter.val)
        }
        _ => return Err(format!("unsupported shader expression {expression}")),
    };
    bindings.get(&key).cloned().ok_or_else(|| format!("unbound shader variable {key}"))
}

pub fn operation(library: &Kv, name: &str, arguments: &[Value], fragment: bool) -> Result<Value, String> {
    let types = arguments.iter().map(|value| value.kind.as_str()).collect::<Vec<_>>();
    if let Some(builtin) = name.strip_prefix("glsl/_") {
        let intrinsic = OPERATIONS
            .iter()
            .find(|entry| entry.name == builtin)
            .ok_or_else(|| format!("unknown GLSL intrinsic {name}"))?;
        if !intrinsic.registered(library)? || intrinsic.inputs != types {
            return Err(format!("invalid GLSL declaration or arguments for {name}"));
        }
        if builtin == "fwidth" && !fragment {
            return Err("glsl/_fwidth requires the fragment stage".into());
        }
        return Ok(Value::call(intrinsic.output, intrinsic.operation, arguments));
    }
    let (kind, symbol) = match (name, types.as_slice()) {
        ("ndarray/_fill", [SCALAR, SCALAR]) => (PAIR, "vec2"),
        ("ndarray/_fill", [SCALAR, SCALAR, SCALAR]) => (VECTOR, "vec3"),
        ("ndarray/_fill", [SCALAR, SCALAR, SCALAR, SCALAR]) => (POSITION, "vec4"),
        ("_neg" | "_sub", [SCALAR]) => (SCALAR, "-"),
        ("_add", [SCALAR, SCALAR]) => (SCALAR, "+"),
        ("_sub", [SCALAR, SCALAR]) => (SCALAR, "-"),
        ("_mul", [SCALAR, SCALAR]) => (SCALAR, "*"),
        ("_div", [SCALAR, SCALAR]) => (SCALAR, "/"),
        ("_lt", [SCALAR, SCALAR]) => ("bool", "<"),
        ("_le", [SCALAR, SCALAR]) => ("bool", "<="),
        ("_gt", [SCALAR, SCALAR]) => ("bool", ">"),
        ("_ge", [SCALAR, SCALAR]) => ("bool", ">="),
        ("_eq", [SCALAR, SCALAR]) => ("bool", "=="),
        ("_neq", [SCALAR, SCALAR]) => ("bool", "!="),
        _ => return Err(format!("unsupported shader call {name}({})", types.join(", "))),
    };
    Ok(Value::call(kind, symbol, arguments))
}
