use kvlanglayout::{ast::Param, Kv};
use rwkernellayout::{cpu_bindings, register_rwkernels, source_digest};
use std::{env, fs, path::Path, process::ExitCode};

fn source(path: &str) -> Result<String, String> {
    fs::read_to_string(path).map_err(|error| format!("{path}: {error}"))
}

fn parameter_types(parameters: &[Param]) -> String {
    parameters.iter().map(|parameter| parameter.ty.as_str()).collect::<Vec<_>>().join(" ")
}

fn hex_digest(digest: [u8; 32]) -> String {
    digest.iter().map(|byte| format!("{byte:02x}")).collect()
}

fn run(arguments: &[String]) -> Result<(), String> {
    match arguments {
        [action, paths @ ..] if action == "--digest" && !paths.is_empty() => {
            for path in paths {
                let digest = source_digest(Path::new(path), &source(path)?)
                    .map_err(|error| format!("{path}: {error}"))?;
                println!("{}", hex_digest(digest));
            }
        }
        [action, architecture, paths @ ..] if action == "--select-c" && !paths.is_empty() && paths.len() % 2 == 0 => {
            let sources = paths.as_chunks::<2>().0.iter().map(|[relative, path]| {
                Ok((relative.as_str(), Path::new(path), source(path)?))
            }).collect::<Result<Vec<_>, String>>()?;
            for binding in cpu_bindings(architecture, &sources)? {
                let signature = binding.signature;
                println!("{}\t{}\t{}\t{}\t{}\t{}", signature.name, binding.target,
                    parameter_types(&signature.params), parameter_types(&signature.returns),
                    hex_digest(binding.digest), binding.path.display());
            }
        }
        [connection, compiler, paths @ ..] if !connection.starts_with('-') && !paths.is_empty() => {
            let host = paths[0] == "--host";
            let paths = &paths[usize::from(host)..];
            if paths.is_empty() { return Err("missing rwkernel source".into()); }
            let sources = paths.iter().map(|path| source(path).map(|text| (Path::new(path), text)))
                .collect::<Result<Vec<_>, _>>()?;
            let mut library = Kv::try_conn(connection)?;
            library.mkindex("/lib/")?;
            register_rwkernels(&mut library, sources.iter().map(|(path, text)| (*path, compiler.as_str(), text.as_str(), host)))?;
        }
        _ => return Err("usage: rwkernellayout <connection> <clang|gcc|rustc|nvcc> [--host] <source>... \n       rwkernellayout --digest <source>... \n       rwkernellayout --select-c <architecture> <relative-path> <source> ...".into()),
    }
    Ok(())
}

fn main() -> ExitCode {
    match run(&env::args().skip(1).collect::<Vec<_>>()) {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("{error}");
            ExitCode::FAILURE
        }
    }
}
