use crate::compile::{Kernel, Value};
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
    let mut source = format!(
        "@kvlang_parameters = constant [2 x i16] [i16 {}, i16 {}]\ndefine void @{symbol}(ptr %reads, ptr %writes) {{\n",
        kernel.inputs, kernel.results.len()
    );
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
    let source = llvm(kernel);
    let directory = std::env::temp_dir().join(format!("v9-{}", std::process::id()));
    std::fs::create_dir(&directory).map_err(|error| error.to_string())?;
    let output = directory.join(format!("kernel{}", std::env::consts::DLL_SUFFIX));
    let compile = || -> std::io::Result<Vec<u8>> {
        let mut child = Command::new("clang")
            .args([
                "-x",
                "ir",
                "-O3",
                "-shared",
                "-fPIC",
                "-Wno-override-module",
            ])
            .args(["-", "-o"])
            .arg(&output)
            .stdin(Stdio::piped())
            .spawn()?;
        let sent = child.stdin.take().unwrap().write_all(source.as_bytes());
        let status = child.wait()?;
        sent?;
        if !status.success() {
            return Err(std::io::Error::other(status.to_string()));
        }
        std::fs::read(&output)
    };
    let image = compile().map_err(|error| format!("clang: {error}"));
    std::fs::remove_dir_all(directory).map_err(|error| error.to_string())?;
    image
}
