use kvlanglayout::{code, parser, Kv};

pub const SCALAR: &str = "float32";
pub const VECTOR: &str = "[3]float32";
pub const MATRIX: &str = "[4,4]float32";
pub const POSITION: &str = "[4]float32";

pub struct Operation {
    pub name: &'static str,
    pub inputs: &'static [&'static str],
    pub output: &'static str,
    pub operation: &'static str,
}

const fn operation(
    name: &'static str,
    inputs: &'static [&'static str],
    output: &'static str,
    operation: &'static str,
) -> Operation {
    Operation { name, inputs, output, operation }
}

pub const OPERATIONS: &[Operation] = &[
    operation("abs", &[SCALAR], SCALAR, "abs"),
    operation("add", &[VECTOR, VECTOR], VECTOR, "+"),
    operation("cos", &[SCALAR], SCALAR, "cos"),
    operation("cross", &[VECTOR, VECTOR], VECTOR, "cross"),
    operation("dot", &[VECTOR, VECTOR], SCALAR, "dot"),
    operation("exp", &[SCALAR], SCALAR, "exp"),
    operation("float32", &["int64"], SCALAR, "float"),
    operation("fract", &[SCALAR], SCALAR, "fract"),
    operation("fwidth", &[SCALAR], SCALAR, "fwidth"),
    operation("max", &[SCALAR, SCALAR], SCALAR, "max"),
    operation("mix", &[VECTOR, VECTOR, SCALAR], VECTOR, "mix"),
    operation("normalize", &[VECTOR], VECTOR, "normalize"),
    operation("pow", &[SCALAR, SCALAR], SCALAR, "pow"),
    operation("reflect", &[VECTOR, VECTOR], VECTOR, "reflect"),
    operation("scale", &[VECTOR, SCALAR], VECTOR, "*"),
    operation("sin", &[SCALAR], SCALAR, "sin"),
    operation("smoothstep", &[SCALAR, SCALAR, SCALAR], SCALAR, "smoothstep"),
    operation("sqrt", &[SCALAR], SCALAR, "sqrt"),
    operation("subtract", &[VECTOR, VECTOR], VECTOR, "-"),
    operation("transform", &[MATRIX, POSITION], POSITION, "*"),
    operation("vectorpower", &[VECTOR, VECTOR], VECTOR, "pow"),
];

impl Operation {
    fn signature(&self, library: &Kv) -> Result<kvlanglayout::ast::FuncSig, String> {
        let inputs = self.inputs.iter().map(|ty| format!("R {ty}")).collect::<Vec<_>>().join(", ");
        let definition = format!("def glsl/_{}({inputs}) -> (W {}) on gpu", self.name, self.output);
        let declaration = parser::parse_rwkernel_declaration(&definition).map_err(|error| error.string())?;
        let signature = declaration.sig;
        let path = format!("/lib/{}/.implementation/", signature.name);
        if !library.list(&path, false, true).is_empty() {
            return Err(format!("{} conflicts with a GLSL intrinsic", signature.name));
        }
        Ok(signature)
    }

    pub fn registered(&self, library: &Kv) -> Result<bool, String> {
        code::unchanged_declaration(library, &self.signature(library)?, true)
    }
}

pub fn register(library: &mut Kv) -> Result<(), String> {
    library.mkindex("/lib/")?;
    for intrinsic in OPERATIONS {
        code::declare_rwkernel(library, &intrinsic.signature(library)?, true)?;
    }
    Ok(())
}
