



pub fn is_int_kind(k: &str) -> bool {
    matches!(
        k,
        "int8" | "int16" | "int32" | "int64" | "uint8" | "uint16" | "uint32" | "uint64"
    )
}

pub fn is_float_kind(k: &str) -> bool {
    k == "float32" || k == "float64"
}

pub fn is_unsigned_kind(k: &str) -> bool {
    matches!(k, "uint8" | "uint16" | "uint32" | "uint64")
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
    if text.contains(['.', 'e', 'E']) {
        "float64"
    } else if text.parse::<i64>().is_err() && !text.starts_with('-') {
        "uint64"
    } else {
        "int64"
    }
}

pub fn number_body(text: &str, kind: &str) -> Result<Vec<u8>, String> {
    let actual = number_langtype(text);
    if is_float_kind(kind) != is_float_kind(actual) {
        return Err(format!("cannot assign {actual} to {kind}"));
    }
    let overflow = || format!("literal {text} out of range for {kind}");
    match kind {
        "float32" => text.parse::<f32>().ok().filter(|value| value.is_finite())
            .map(|value| value.to_le_bytes().to_vec()).ok_or_else(overflow),
        "float64" => text.parse::<f64>().ok().filter(|value| value.is_finite())
            .map(|value| value.to_le_bytes().to_vec()).ok_or_else(overflow),
        _ => {
            let width = int_kind_width(kind);
            if width == 0 { return Err(format!("unknown numeric type {kind}")); }
            let value = text.parse::<i128>().map_err(|_| overflow())?;
            let signed = !is_unsigned_kind(kind);
            let limit = 1i128 << (width - i32::from(signed));
            let minimum = if signed { -limit } else { 0 };
            if !(minimum..limit).contains(&value) { return Err(overflow()); }
            Ok(value.to_le_bytes()[..width as usize / 8].to_vec())
        }
    }
}
