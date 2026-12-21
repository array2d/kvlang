use crate::compile::{Function, Implementation, Kernel, Operation, Scalar, Value};
use object::{Object, ObjectSection, ObjectSymbol};
use std::collections::BTreeSet;
use std::fmt::Write;
use std::io::Write as _;
use std::process::{Command, Stdio};

fn scalar_function(
    entry: &Implementation,
    index: usize,
    declarations: &mut BTreeSet<String>,
) -> Result<String, String> {
    let name = entry.name.rsplit('/').next().unwrap();
    if !name.starts_with('_') || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_') {
        return Err(format!("{name}: expected a C identifier"));
    }
    let ctype = |kind| {
        if kind == Scalar::Float {
            "double"
        } else {
            "uint64_t"
        }
    };
    let ty = if entry.kind == Scalar::Float {
        "double"
    } else {
        "i64"
    };
    let mut declaration = Vec::new();
    let mut parameters = Vec::new();
    let mut arguments = Vec::new();
    let mut instructions = Vec::new();
    for (i, (&kind, &union)) in entry.inputs.iter().zip(&entry.unions).enumerate() {
        let floating = kind == Scalar::Float && !union;
        let input = if floating { "double" } else { "uint64_t" };
        let word = if floating { "double" } else { "i64" };
        parameters.push(format!("{input} arg{i}"));
        instructions.push(format!("{word} %{i}"));
        if union {
            declaration.push("RWKernelArgument");
            arguments.push(format!("(RWKernelArgument){{arg{i}, {}}}", kind as u8));
        } else {
            declaration.push(input);
            arguments.push(format!("arg{i}"));
        }
    }
    let result = ctype(entry.kind);
    let declaration = format!("{result} rwkernel{name}({});", declaration.join(", "));
    let source = format!(
        "#include <stdint.h>\n{}\n{declaration}\n{result} invoke({}) {{ return rwkernel{name}({}); }}",
        entry.source, parameters.join(", "), arguments.join(", ")
    );
    let module = clang_text(
        &source,
        &["-x", "c", "-std=c11", "-fno-math-errno", "-S", "-emit-llvm"],
    )?;
    let mut definitions = module
        .lines()
        .filter(|line| line.starts_with("define ") && line.contains(" @invoke("));
    let header = definitions.next().ok_or("missing C definition")?;
    if definitions.next().is_some() || !header.contains(&format!(" {ty} @invoke(")) {
        return Err(format!("expected one definition of rwkernel{name}"));
    }
    for line in module.lines().filter(|line| line.starts_with("declare ")) {
        let (signature, group) = line
            .split_once(" #")
            .ok_or("missing intrinsic attributes")?;
        let attributes = module
            .lines()
            .find(|text| text.starts_with(&format!("attributes #{group} = ")))
            .unwrap_or("");
        if !signature.contains(" @llvm.")
            || !attributes.contains("speculatable")
            || !(attributes.contains("memory(none)") || attributes.contains("readnone"))
        {
            return Err(format!("external or effectful call: {signature}"));
        }
        declarations.insert(signature.to_owned());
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
            ["ret", kind, value] if *kind == ty && word(value) => {}
            [_, "=", "tail", "call", signature @ ..] | [_, "=", "call", signature @ ..]
                if signature
                    .windows(2)
                    .any(|words| words[0] == ty && words[1].starts_with("@llvm."))
                    && !line.contains("poison")
                    && !line.contains(" undef") => {}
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
            _ => return Err(format!("expected pure scalar arithmetic, got {line}")),
        }
    }
    let parameters = instructions.join(", ");
    Ok(format!(
        "define internal {ty} @implementation{index}({parameters}) alwaysinline {{{body}\n}}\n"
    ))
}

fn binary(source: &mut String, row: usize, operation: &str, values: &[String]) -> String {
    let (left, right) = (&values[0], &values[1]);
    let result = format!("%result{row}");
    match operation{
        "sdiv"|"srem"=>{
            source.push_str(&format!("  %zero{row} = icmp eq i64 {right}, 0
  br i1 %zero{row}, label %division_error{row}, label %division{row}
division_error{row}:
  ret i32 -{}
division{row}:
  %negative{row} = icmp eq i64 {right}, -1
  %safe{row} = select i1 %negative{row}, i64 1, i64 {right}
  %quotient{row} = {operation} i64 {left}, %safe{row}
",libc::EDOM));
            if operation=="srem"{return format!("%quotient{row}");}
            source.push_str(&format!("  %inverse{row} = sub i64 0, {left}
  {result} = select i1 %negative{row}, i64 %inverse{row}, i64 %quotient{row}\n"));
        }
        "shl"|"ashr"=>source.push_str(&format!("  %count{row} = and i64 {right}, 63\n  {result} = {operation} i64 {left}, %count{row}\n")),
        op if op.starts_with("icmp")=>source.push_str(&format!("  %condition{row} = {op} i64 {left}, {right}\n  {result} = zext i1 %condition{row} to i64\n")),
        _=>writeln!(source,"  {result} = {operation} i64 {left}, {right}").unwrap(),
    }
    result
}

fn function(source: &mut String, kernel: &Kernel, index: usize, function: &Function) {
    use Operation::*;
    write!(source, "define internal i32 @function{index}(i32 %depth").unwrap();
    for input in 0..function.inputs {
        write!(source, ", i64 %input{input}").unwrap();
    }
    for slot in function.results() {
        write!(source, ", ptr %out{slot}").unwrap();
    }
    source.push_str(") alwaysinline {\n");
    for i in 0..function.slots.len() {
        writeln!(source, "  %slot{i} = alloca i64").unwrap();
    }
    for i in 0..function.inputs {
        writeln!(source, "  store i64 %input{i}, ptr %slot{i}").unwrap();
    }
    source.push_str(&format!(
        "  %excess = icmp ugt i32 %depth, 256
  br i1 %excess, label %overflow, label %body
overflow:
  ret i32 -{}
body:
  %nested = add i32 %depth, 1
  br label %row1\n",
        libc::EOVERFLOW
    ));
    for (&row, step) in &function.rows {
        writeln!(source, "row{row}:").unwrap();
        let mut values = Vec::new();
        for (column, value) in step.reads.iter().enumerate() {
            let operand = match value {
                Value::Constant(bits, _) => bits.to_string(),
                Value::Slot(slot) => {
                    let name = format!("%read{row}_{column}");
                    writeln!(source, "  {name} = load i64, ptr %slot{slot}").unwrap();
                    name
                }
            };
            values.push(operand);
        }
        let next = row + 1;
        let result = match step.operation {
            Jump(to) => {
                writeln!(source, "  br label %row{to}").unwrap();
                continue;
            }
            Branch(yes, no) => {
                writeln!(source,"  %test{row} = icmp ne i64 {}, 0\n  br i1 %test{row}, label %row{yes}, label %row{no}",values[0]).unwrap();
                continue;
            }
            Return => {
                for (slot, value) in function.results().zip(values) {
                    writeln!(source, "  store i64 {value}, ptr %out{slot}").unwrap();
                }
                source.push_str("  ret i32 0\n");
                continue;
            }
            Tail => {
                for (input, value) in values.iter().enumerate() {
                    writeln!(source, "  store i64 {value}, ptr %slot{input}").unwrap();
                }
                source.push_str("  br label %row1\n");
                continue;
            }
            Call(callee) => {
                write!(
                    source,
                    "  %status{row} = call i32 @function{callee}(i32 %nested"
                )
                .unwrap();
                for value in values {
                    write!(source, ", i64 {value}").unwrap();
                }
                for slot in &step.writes {
                    write!(source, ", ptr %slot{slot}").unwrap();
                }
                writeln!(source,")\n  %ok{row} = icmp eq i32 %status{row}, 0\n  br i1 %ok{row}, label %row{next}, label %error{row}\nerror{row}:\n  ret i32 %status{row}").unwrap();
                continue;
            }
            Copy => values.remove(0),
            Binary(operation) => binary(source, row, operation, &values),
            Source(entry) => {
                let implementation = &kernel.implementations[entry];
                let floating = implementation.kind == Scalar::Float;
                let ty = if floating { "double" } else { "i64" };
                let mut arguments = Vec::new();
                for (i, value) in values.iter().enumerate() {
                    if implementation.inputs[i] == Scalar::Float && !implementation.unions[i] {
                        writeln!(source, "  %number{row}_{i} = bitcast i64 {value} to double")
                            .unwrap();
                        arguments.push(format!("double %number{row}_{i}"));
                    } else {
                        arguments.push(format!("i64 {value}"));
                    }
                }
                writeln!(
                    source,
                    "  %call{row} = call {ty} @implementation{entry}({})",
                    arguments.join(", ")
                )
                .unwrap();
                if floating {
                    writeln!(source, "  %bits{row} = bitcast double %call{row} to i64").unwrap();
                    format!("%bits{row}")
                } else {
                    format!("%call{row}")
                }
            }
        };
        writeln!(
            source,
            "  store i64 {result}, ptr %slot{}\n  br label %row{next}",
            step.writes[0]
        )
        .unwrap();
    }
    source.push_str("}\n");
}

pub fn llvm(kernel: &Kernel) -> Result<String, String> {
    let mut source = String::new();
    let mut declarations = BTreeSet::new();
    for (index, entry) in kernel.implementations.iter().enumerate() {
        source.push_str(
            &scalar_function(entry, index, &mut declarations)
                .map_err(|error| format!("{}: {error}", entry.name))?,
        );
    }
    for signature in declarations {
        writeln!(source, "{signature}").unwrap();
    }
    for (index, body) in kernel.functions.iter().enumerate() {
        function(&mut source, kernel, index, body);
    }
    let root = &kernel.functions[0];
    let symbol = kernel.name.rsplit('/').next().unwrap();
    writeln!(
        source,
        "define i32 @\"{symbol}\"(ptr %reads, ptr %writes) {{"
    )
    .unwrap();
    let mut arguments = String::from("i32 1");
    for index in 0..root.inputs {
        writeln!(source,"  %address{index} = getelementptr i64, ptr %reads, i64 {index}\n  %input{index} = load i64, ptr %address{index}").unwrap();
        if root.slots[index] == Scalar::Boolean {
            writeln!(source,"  %valid{index} = icmp ule i64 %input{index}, 1\n  br i1 %valid{index}, label %next{index}, label %invalid{index}\ninvalid{index}:\n  ret i32 -{}\nnext{index}:",libc::EINVAL).unwrap();
        }
        write!(arguments, ", i64 %input{index}").unwrap();
    }
    for index in 0..root.outputs {
        writeln!(
            source,
            "  %output{index} = getelementptr i64, ptr %writes, i64 {index}"
        )
        .unwrap();
        write!(arguments, ", ptr %output{index}").unwrap();
    }
    writeln!(
        source,
        "  %status = call i32 @function0({arguments})\n  ret i32 %status\n}}"
    )
    .unwrap();
    let optimized = clang_text(&source, &["-x", "ir", "-S", "-emit-llvm"])?;
    if optimized
        .lines()
        .filter(|line| line.starts_with("define "))
        .count()
        != 1
        || optimized.lines().any(|line| {
            (line.starts_with("declare ") || line.contains(" call ")) && !line.contains("@llvm.")
        })
    {
        return Err(format!("{symbol}: LLVM did not fully inline the kernel"));
    }
    Ok(optimized)
}

fn cuda_body(
    kernel: &Kernel,
    function: &Function,
    mut slots: Vec<String>,
    source: &mut String,
    counter: &mut usize,
) -> Result<Vec<String>, String> {
    slots.resize(function.slots.len(), String::new());
    for step in function.rows.values() {
        let values: Vec<_> = step
            .reads
            .iter()
            .map(|value| match value {
                Value::Constant(bits, _) => format!("{}ULL", *bits as u64),
                Value::Slot(index) => slots[*index].clone(),
            })
            .collect();
        let output = match step.operation {
            Operation::Return => return Ok(values),
            Operation::Copy => values,
            Operation::Call(index) => {
                cuda_body(kernel, &kernel.functions[index], values, source, counter)?
            }
            Operation::Binary(operation) => {
                let token = match operation {
                    "add" => "+",
                    "sub" => "-",
                    "mul" => "*",
                    _ => return Err(format!("CUDA cannot lower {operation}")),
                };
                let name = format!("value{counter}");
                *counter += 1;
                writeln!(
                    source,
                    "    const Word {name} = {} {token} {};",
                    values[0], values[1]
                )
                .unwrap();
                vec![name]
            }
            _ => return Err("CUDA requires straight-line arithmetic".into()),
        };
        for (&slot, value) in step.writes.iter().zip(output) {
            slots[slot] = value;
        }
    }
    Err("CUDA requires a return".into())
}

pub fn cuda(kernel: &Kernel) -> Result<String, String> {
    let root = &kernel.functions[0];
    if root.inputs != 3
        || root.outputs != 1
        || root.slots.iter().any(|&kind| kind != Scalar::Integer)
    {
        return Err("CUDA requires three integer inputs and one output".into());
    }
    let symbol = kernel.name.rsplit('/').next().unwrap();
    let mut source=format!("typedef unsigned long long Word;\nextern \"C\" __global__ void {symbol}(const Word *values, Word input1, Word input2, Word *output, Word count) {{\n    const Word index = (Word)blockIdx.x * blockDim.x + threadIdx.x;\n    if (index >= count) return;\n    const Word input0 = values[index];\n");
    let result = cuda_body(
        kernel,
        root,
        (0..3).map(|i| format!("input{i}")).collect(),
        &mut source,
        &mut 0,
    )?;
    writeln!(source, "    output[index] = {};\n}}", result[0]).unwrap();
    Ok(source)
}
fn clang_text(source: &str, arguments: &[&str]) -> Result<String, String> {
    String::from_utf8(clang(source, arguments)?).map_err(|error| error.to_string())
}

fn clang(source: &str, arguments: &[&str]) -> Result<Vec<u8>, String> {
    let mut child = Command::new("clang")
        .args([
            "-O3",
            "-fPIC",
            "-fno-vectorize",
            "-fno-slp-vectorize",
            "-Wno-override-module",
        ])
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

pub fn build(kernel: &Kernel) -> Result<(&'static str, Vec<u8>, bool), String> {
    let module = llvm(kernel)?;
    let can_fail = module
        .lines()
        .map(str::trim)
        .any(|line| line.starts_with("ret i32 ") && line != "ret i32 0");
    let object = clang(&module, &["-x", "ir", "-c"])?;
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
    if let Some(dependency) = file
        .symbols()
        .find(|symbol| symbol.is_undefined() && symbol.name().is_ok_and(|value| !value.is_empty()))
    {
        return Err(format!(
            "{name}: unresolved external symbol {}",
            dependency.name().unwrap()
        ));
    }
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
    Ok((architecture, code.to_vec(), can_fail))
}
