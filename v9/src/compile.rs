
pub const CELL: usize = 8;

pub enum Operand {
    Constant(Vec<u8>),
    FrameLocal { name: String, deref: bool },
    Target(i64),
}

impl Operand {
    pub fn from_slot(langtype: &str, body: &[u8]) -> Option<Operand> {
        if langtype == "rwir" {
            let text = String::from_utf8_lossy(&body[5.min(body.len())..]).into_owned();
            let name = text.split('\0').next().unwrap_or("").trim().to_string();
            let (deref, name) = match name.strip_prefix('*') {
                Some(rest) => (true, rest.to_string()),
                None => (false, name),
            };
            return Some(Operand::FrameLocal { name, deref });
        }
        let mut cell = [0u8; CELL];
        let n = body.len().min(CELL);
        cell[..n].copy_from_slice(&body[..n]);
        Some(Operand::Constant(cell.to_vec()))
    }
}

pub fn op_word(opcode: u16, reads: u8, writes: u8, next_distance: u8) -> [u8; CELL] {
    let word = (opcode as u64)
        | ((reads as u64) << 16)
        | ((writes as u64) << 20)
        | ((next_distance as u64) << 24);
    word.to_le_bytes()
}

pub fn operand_cell(kind: u8, payload: u64, deref: bool) -> [u8; CELL] {
    let mut word = ((kind as u64) << 62) | (payload & ((1u64 << 62) - 1));
    if deref {
        word |= 1u64 << 63;
    }
    word.to_le_bytes()
}

pub const KIND_LITERAL: u8 = 0;
pub const KIND_ADDRBUF: u8 = 2;
pub const KIND_TARGET: u8 = 3;


pub fn scalar_width(langtype: &str) -> Option<u64> {
    let w = match langtype {
        "bool" | "int8" | "uint8" => 1,
        "int16" | "uint16" => 2,
        "int32" | "uint32" | "float32" | "char/utf32" => 4,
        "int64" | "uint64" | "float64" => 8,
        _ => return None,
    };
    Some(w)
}
