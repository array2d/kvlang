use crate::compile::{Implementation, Instruction, Kernel, Value};
use object::{Object, ObjectSection, ObjectSymbol};
use std::fmt::Write;
use std::io::Write as _;
use std::process::{Command, Stdio};

fn scalar_function(entry: &Implementation, index: usize) -> Result<String, String> {
    let name = entry.name.rsplit('/').next().unwrap();
    if !name.starts_with('_')
        || !name
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || byte == b'_')
    {
        return Err(format!("{name}: expected a C identifier"));
    }
    let types = vec!["uint64_t"; entry.inputs].join(", ");
    let source = format!(
        "#include <stdint.h>\nuint64_t rwkernel{name}({types});\n{}",
        entry.source
    );
    let module = clang_text(&source, &["-x", "c", "-std=c11", "-S", "-emit-llvm"])?;
    let mut definitions = module.lines().filter(|line| line.starts_with("define "));
    let header = definitions.next().ok_or("missing C definition")?;
    if definitions.next().is_some() || !header.contains(&format!(" @rwkernel{name}(")) {
        return Err(format!("expected one definition of rwkernel{name}"));
    }
    let (_, definition) = module.split_once(header).unwrap();
    let (body, _) = definition
        .split_once("\n}")
        .ok_or("missing LLVM function body")?;
    let mut masked = Vec::new();
    let word = |value: &str| value.starts_with('%') || value.parse::<i64>().is_ok();
    for line in body.lines().filter(|line| !line.is_empty()) {
        let fields: Vec<_> = line.split_whitespace().collect();
        match fields.as_slice() {
            ["ret", "i64", value] if word(value) => {}
            [result, "=", operation, "i64", left, right]
                if word(left.trim_end_matches(',')) && word(right) =>
            {
                match *operation {
                    "and" if *right == "63" => masked.push(*result),
                    "add" | "sub" | "mul" | "and" | "or" | "xor" => {}
                    "shl" | "lshr" | "ashr"
                        if masked.contains(right)
                            || right.parse::<u8>().is_ok_and(|count| count < 64) => {}
                    _ => return Err(format!("unsupported integer operation: {line}")),
                }
            }
            _ => return Err(format!("expected pure integer arithmetic, got {line}")),
        }
    }
    let parameters = (0..entry.inputs)
        .map(|slot| format!("i64 %{slot}"))
        .collect::<Vec<_>>()
        .join(", ");
    Ok(format!(
        "define internal i64 @implementation{index}({parameters}) alwaysinline {{{body}\n}}\n"
    ))
}

pub fn llvm(kernel: &Kernel) -> Result<String, String> {
    let symbol = kernel.name.rsplit('/').next().unwrap();
    let operand = |value| match value {
        Value::Input(index) => format!("%input{index}"),
        Value::Local(index) => format!("%value{index}"),
        Value::Constant(bits) => (bits as i64).to_string(),
    };
    let mut source = String::new();
    for (index, entry) in kernel.implementations.iter().enumerate() {
        source.push_str(
            &scalar_function(entry, index).map_err(|reason| format!("{}: {reason}", entry.name))?,
        );
    }
    writeln!(
        source,
        "define void @\"{symbol}\"(ptr %reads, ptr %writes) {{"
    )
    .unwrap();
    for index in 0..kernel.inputs {
        writeln!(source, "  %address{index} = getelementptr i64, ptr %reads, i64 {index}\n  %input{index} = load i64, ptr %address{index}").unwrap();
    }
    for (index, instruction) in kernel.instructions.iter().enumerate() {
        write!(source, "  %value{index} = ").unwrap();
        match instruction {
            Instruction::Arithmetic(operation, left, right) => {
                writeln!(
                    source,
                    "{operation} i64 {}, {}",
                    operand(*left),
                    operand(*right)
                )
                .unwrap();
            }
            Instruction::Call(entry, arguments) => {
                let inputs = arguments
                    .iter()
                    .map(|&value| format!("i64 {}", operand(value)))
                    .collect::<Vec<_>>()
                    .join(", ");
                writeln!(source, "call i64 @implementation{entry}({inputs})").unwrap();
            }
        }
    }
    for (index, &result) in kernel.results.iter().enumerate() {
        writeln!(source, "  %output{index} = getelementptr i64, ptr %writes, i64 {index}\n  store i64 {}, ptr %output{index}", operand(result)).unwrap();
    }
    source.push_str("  ret void\n}\n");
    if kernel.implementations.is_empty() {
        return Ok(source);
    }
    let optimized = clang_text(&source, &["-x", "ir", "-S", "-emit-llvm"])?;
    if optimized
        .lines()
        .filter(|line| line.starts_with("define "))
        .count()
        != 1
        || optimized.contains(" call ")
        || optimized.contains("declare ")
    {
        return Err(format!("{symbol}: LLVM did not fully inline the kernel"));
    }
    Ok(optimized)
}

pub fn cuda(kernel: &Kernel) -> Result<String, String> {
    if kernel.inputs != 3 || kernel.results.len() != 1 {
        return Err("CUDA requires three inputs and one output".into());
    }
    let symbol = kernel.name.rsplit('/').next().unwrap();
    let operand = |value| match value {
        Value::Input(index) => format!("input{index}"),
        Value::Local(index) => format!("value{index}"),
        Value::Constant(bits) => format!("{bits}ULL"),
    };
    let mut source = format!(
        "typedef unsigned long long Word;\nextern \"C\" __global__ void {symbol}(const Word *values, Word input1, Word input2, Word *output, Word count) {{\n    const Word index = (Word)blockIdx.x * blockDim.x + threadIdx.x;\n    if (index >= count) return;\n    const Word input0 = values[index];\n"
    );
    for (index, instruction) in kernel.instructions.iter().enumerate() {
        let &Instruction::Arithmetic(operation, left, right) = instruction else {
            return Err("CUDA cannot fuse a CPU implementation".into());
        };
        let token = match operation {
            "add" => "+",
            "sub" => "-",
            "mul" => "*",
            _ => unreachable!(),
        };
        writeln!(
            source,
            "    const Word value{index} = {} {token} {};",
            operand(left),
            operand(right)
        )
        .unwrap();
    }
    writeln!(
        source,
        "    output[index] = {};\n}}",
        operand(kernel.results[0])
    )
    .unwrap();
    Ok(source)
}

fn clang_text(source: &str, arguments: &[&str]) -> Result<String, String> {
    String::from_utf8(clang(source, arguments)?).map_err(|error| error.to_string())
}

fn clang(source: &str, arguments: &[&str]) -> Result<Vec<u8>, String> {
    let mut child = Command::new("clang")
        .args(["-O3", "-fPIC", "-fno-slp-vectorize", "-Wno-override-module"])
        .args(arguments)
        .args(["-", "-o", "-"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(|error| format!("clang: {error}"))?;
    let sent = child.stdin.take().unwrap().write_all(source.as_bytes());
    let output = child
        .wait_with_output()
        .map_err(|error| error.to_string())?;
    sent.map_err(|error| error.to_string())?;
    if !output.status.success() {
        return Err(format!("clang: {}", output.status));
    }
    Ok(output.stdout)
}

pub fn build(kernel: &Kernel) -> Result<(&'static str, Vec<u8>), String> {
    let object = clang(&llvm(kernel)?, &["-x", "ir", "-c"])?;
    let file = object::File::parse(object.as_slice()).map_err(|error| error.to_string())?;
    let architecture = match file.architecture() {
        object::Architecture::Aarch64 => "aarch64",
        object::Architecture::X86_64 => "x86_64",
        other => return Err(format!("unsupported CPU: {other:?}")),
    };
    let name = kernel.name.rsplit('/').next().unwrap();
    let prefix = if file.format() == object::BinaryFormat::MachO {
        "_"
    } else {
        ""
    };
    let symbol = file
        .symbol_by_name(&format!("{prefix}{name}"))
        .ok_or_else(|| format!("missing entry {name}"))?;
    let section = file
        .section_by_index(symbol.section_index().ok_or("missing code section")?)
        .map_err(|error| error.to_string())?;
    if section.kind() != object::SectionKind::Text
        || symbol.address() != section.address()
        || section.relocations().next().is_some()
    {
        return Err(format!(
            "{name}: expected standalone code at offset zero without relocations"
        ));
    }
    let code = section.data().map_err(|error| error.to_string())?;
    if code.is_empty() {
        return Err(format!("{name}: empty code section"));
    }
    Ok((architecture, code.to_vec()))
}
