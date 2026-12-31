pub fn is_int_kind(kind: &str) -> bool {
    int_kind_width(kind) != 0
}

pub fn is_float_kind(k: &str) -> bool {
    k == "float32" || k == "float64"
}

pub fn is_unsigned_kind(k: &str) -> bool {
    k.starts_with('u') && is_int_kind(k)
}

pub fn is_num_kind(k: &str) -> bool {
    is_int_kind(k) || is_float_kind(k)
}

pub fn int_kind_width(k: &str) -> i32 {
    match k {
        "int8" | "uint8" => 8,
        "int16" | "uint16" => 16,
        "int32" | "uint32" => 32,
        "int64" | "uint64" => 64,
        _ => 0,
    }
}

pub fn wider_int_kind(ak: &str, bk: &str) -> String {
    let (aw, bw) = (int_kind_width(ak), int_kind_width(bk));
    let (au, bu) = (is_unsigned_kind(ak), is_unsigned_kind(bk));
    if au == bu {
        return if aw >= bw {
            ak.to_string()
        } else {
            bk.to_string()
        };
    }
    let w = aw.max(bw);
    match w {
        8 => "int16".to_string(),
        16 => "int32".to_string(),
        _ => "int64".to_string(),
    }
}

pub fn wider_float_kind(ak: &str, bk: &str) -> String {
    if ak == "float64" || bk == "float64" {
        "float64".to_string()
    } else if ak == "float32" || bk == "float32" {
        "float32".to_string()
    } else {
        "float64".to_string()
    }
}

pub fn wider_num_kind(ak: &str, bk: &str) -> String {
    if is_int_kind(ak) && is_int_kind(bk) {
        return wider_int_kind(ak, bk);
    }
    if is_float_kind(ak) && is_float_kind(bk) {
        return wider_float_kind(ak, bk);
    }
    if is_float_kind(ak) {
        ak.to_string()
    } else {
        bk.to_string()
    }
}

pub fn op_kind(op: &str, k: &str) -> String {
    if !is_num_kind(k) {
        return String::new();
    }
    match op {
        "pow" | "sqrt" | "exp" | "log" => {
            if is_float_kind(k) {
                k.to_string()
            } else {
                "float64".to_string()
            }
        }
        "mod" => {
            if is_int_kind(k) {
                k.to_string()
            } else {
                String::new()
            }
        }
        "bitand" | "bitor" | "bitxor" | "shl" | "shr" => {
            if is_int_kind(k) {
                if is_unsigned_kind(k) {
                    "uint64".to_string()
                } else {
                    "int64".to_string()
                }
            } else {
                String::new()
            }
        }
        "neg" | "abs" => {
            if is_unsigned_kind(k) {
                String::new()
            } else {
                k.to_string()
            }
        }
        _ => k.to_string(),
    }
}

pub fn num_op(opcode: &str) -> bool {
    matches!(
        opcode,
        "add"
            | "sub"
            | "mul"
            | "div"
            | "neg"
            | "mod"
            | "bitand"
            | "bitor"
            | "bitxor"
            | "shl"
            | "shr"
            | "eq"
            | "neq"
            | "lt"
            | "le"
            | "gt"
            | "ge"
            | "pow"
            | "sqrt"
            | "exp"
            | "log"
            | "abs"
            | "sign"
            | "max"
            | "min"
    )
}


pub fn number_langtype(text: &str) -> &'static str {
    if text.contains('.') {
        "float64"
    } else if text.parse::<i64>().is_err() && !text.starts_with('-') {
        "uint64"
    } else {
        "int64"
    }
}

pub(crate) struct FloatFormat {
    pub width: u32,
    fraction: i32,
    maximum: f64,
}

pub(crate) fn float_format(name: &str) -> Option<FloatFormat> {
    let mut path = name.rsplit('/');
    let (width, fraction, maximum) = match (path.next()?, path.next()) {
        ("e2m1", Some("float4")) => (4, 1, 6.0),
        ("e4m3", Some("float8")) => (8, 3, 448.0),
        ("e5m2", Some("float8")) => (8, 2, 57344.0),
        ("e5m10", Some("float16")) | ("float16", None) => (16, 10, 65504.0),
        ("e8m7", Some("float16")) | ("bfloat16", None) => (16, 7, f32::from_bits(0x7f7f0000) as f64),
        ("e8m23", Some("float32")) | ("float32", None) => (32, 23, f32::MAX as f64),
        ("e11m52", Some("float64")) | ("float64", None) => (64, 52, f64::MAX),
        _ => return None,
    };
    Some(FloatFormat { width, fraction, maximum })
}

impl FloatFormat {
    fn encode(self, text: &str) -> Option<Vec<u8>> {
        if self.width == 32 {
            let number = text.parse::<f32>().ok()?;
            return number.is_finite().then(|| number.to_le_bytes().to_vec());
        }
        let number = text.parse::<f64>().ok()?;
        if !number.is_finite() || number.abs() > self.maximum { return None; }
        if self.width == 64 { return Some(number.to_le_bytes().to_vec()); }
        let bias = (1 << (self.width as i32 - self.fraction - 2)) - 1;
        let exponent = ((number.abs().to_bits() >> 52) as i32 - 1023).max(1 - bias);
        let unit = 2.0_f64.powi(exponent - self.fraction);
        let significand = (number.abs() / unit).round_ties_even() as u16;
        let magnitude = (((exponent + bias - 1) as u16) << self.fraction) + significand;
        let sign = u16::from(number.is_sign_negative()) << (self.width - 1);
        Some((sign | magnitude).to_le_bytes()[..self.width.div_ceil(8) as usize].to_vec())
    }
}

pub fn number_body(text: &str, kind: &str) -> Result<Vec<u8>, String> {
    let actual = number_langtype(text);
    let floating = float_format(kind);
    if floating.is_some() != is_float_kind(actual) {
        return Err(format!("cannot assign {actual} to {kind}"));
    }
    let overflow = || format!("literal {text} out of range for {kind}");
    if let Some(format) = floating {
        return format.encode(text).ok_or_else(overflow);
    }
    let width = int_kind_width(kind);
    if width == 0 { return Err(format!("unknown numeric type {kind}")); }
    let value = text.parse::<i128>().map_err(|_| overflow())?;
    let signed = !is_unsigned_kind(kind);
    let limit = 1i128 << (width - i32::from(signed));
    let minimum = if signed { -limit } else { 0 };
    if !(minimum..limit).contains(&value) { return Err(overflow()); }
    Ok(value.to_le_bytes()[..width as usize / 8].to_vec())
}
