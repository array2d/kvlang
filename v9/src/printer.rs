use crate::compile::{Kernel, Value};
use object::{Object, ObjectSection, ObjectSymbol};
use std::fmt::Write;
use std::io::Write as _;
use std::process::{Command, Stdio};

pub fn llvm(kernel: &Kernel) -> String {
    let symbol = kernel.name.rsplit('/').next().unwrap();
    let operand = |value| match value {
        Value::Input(index) => format!("%input{index}"),
        Value::Local(index) => format!("%value{index}"),
        Value::Constant(bits) => (bits as i64).to_string(),
    };
    let mut source = format!("define void @\"{symbol}\"(ptr %reads, ptr %writes) {{\n");
    for index in 0..kernel.inputs {
        writeln!(source, "  %address{index} = getelementptr i64, ptr %reads, i64 {index}\n  %input{index} = load i64, ptr %address{index}").unwrap();
    }
    for (index, &(operation, left, right)) in kernel.instructions.iter().enumerate() {
        writeln!(
            source,
            "  %value{index} = {operation} i64 {}, {}",
            operand(left),
            operand(right)
        )
        .unwrap();
    }
    for (index, &result) in kernel.results.iter().enumerate() {
        writeln!(source, "  %output{index} = getelementptr i64, ptr %writes, i64 {index}\n  store i64 {}, ptr %output{index}", operand(result)).unwrap();
    }
    source.push_str("  ret void\n}\n");
    source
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
    for (index, &(operation, left, right)) in kernel.instructions.iter().enumerate() {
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

pub fn build(kernel: &Kernel) -> Result<Vec<u8>, String> {
    let mut child = Command::new("clang")
        .args([
            "-x",
            "ir",
            "-O3",
            "-fPIC",
            "-fno-slp-vectorize",
            "-Wno-override-module",
            "-c",
            "-",
            "-o",
            "-",
        ])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(|error| format!("clang: {error}"))?;
    let sent = child
        .stdin
        .take()
        .unwrap()
        .write_all(llvm(kernel).as_bytes());
    let output = child
        .wait_with_output()
        .map_err(|error| error.to_string())?;
    sent.map_err(|error| error.to_string())?;
    if !output.status.success() {
        return Err(format!("clang: {}", output.status));
    }
    let file = object::File::parse(output.stdout.as_slice()).map_err(|error| error.to_string())?;
    let architecture = match file.architecture() {
        object::Architecture::Aarch64 => b"aarch64\0",
        object::Architecture::X86_64 => b"x86_64\0\0",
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
    let ctimes_length = kernel
        .ctimes
        .iter()
        .map(|(key, _)| 8 + key.len() + 1)
        .sum::<usize>();
    let mut image = Vec::with_capacity(16 + ctimes_length + code.len());
    image.extend_from_slice(architecture);
    image.extend_from_slice(&(kernel.inputs as u16).to_le_bytes());
    image.extend_from_slice(&(kernel.results.len() as u16).to_le_bytes());
    image.extend_from_slice(
        &u32::try_from(ctimes_length)
            .map_err(|e| e.to_string())?
            .to_le_bytes(),
    );
    for (key, ctime) in &kernel.ctimes {
        image.extend_from_slice(&ctime.to_le_bytes());
        image.extend_from_slice(key.as_bytes());
        image.push(0);
    }
    image.extend_from_slice(code);
    Ok(image)
}
