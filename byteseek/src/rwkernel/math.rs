use crate::engine::{Engine, KvResult};

pub fn dispatch(eng: &Engine, op: &str, pc: &str) -> KvResult {
    let x = eng.read_f64(pc, 0);
    let dst = eng.write0(pc);
    match op {
        "math/_isnan" => eng.set_xvalue_wire(&dst, "bool", &[x.is_nan() as u8], &[]),
        "math/_isinf" => eng.set_xvalue_wire(&dst, "bool", &[x.is_infinite() as u8], &[]),
        "math/_isfinite" => eng.set_xvalue_wire(&dst, "bool", &[x.is_finite() as u8], &[]),
        _ => {
            let v = match op {
                "math/_sin" => x.sin(),
                "math/_cos" => x.cos(),
                "math/_tan" => x.tan(),
                "math/_asin" => x.asin(),
                "math/_acos" => x.acos(),
                "math/_atan" => x.atan(),
                "math/_atan2" => x.atan2(eng.read_f64(pc, 1)),
                "math/_sinh" => x.sinh(),
                "math/_cosh" => x.cosh(),
                "math/_tanh" => x.tanh(),
                "math/_floor" => x.floor(),
                "math/_ceil" => x.ceil(),
                "math/_round" => x.round(),
                "math/_trunc" => x.trunc(),
                "math/_log2" => x.log2(),
                "math/_log10" => x.log10(),
                "math/_hypot" => x.hypot(eng.read_f64(pc, 1)),
                _ => return Err(format!("unknown math rwkernel: {op}")),
            };
            eng.set_xvalue_wire(&dst, "float64", &v.to_le_bytes(), &[])
        }
    }
}
