use crate::{ast, code, keytree, kvkind, langtype, parser, scanner, Kv};
use std::collections::{HashMap, HashSet};

pub const DEFAULT_LANGUAGE: &str = "English";

fn name(function: &ast::Func) -> String {
    keytree::qualified_name(&function.pkg, &function.sig.name)
}

fn argument(parameter: &ast::Param) -> String {
    if let Some(path) = parameter.fixed_path() { return path.to_owned(); }
    let suffix = if parameter.ty.ends_with("...") { "..." }
        else if langtype::is_xvaluegroup(&parameter.ty) { "/" } else { "" };
    format!("*{}{suffix}", parameter.name)
}

fn forwarded(body: &[ast::Stmt], signature: &ast::FuncSig, absent: Option<&str>) -> Option<String> {
    let [ast::Stmt::Instruction(instruction)] = body else { return None };
    let call = instruction.expr.as_ref()?;
    let expected = |parameter: &ast::Param| {
        if Some(parameter.name.as_str()) == absent { "_".to_owned() } else { argument(parameter) }
    };
    (call.call_kind == ast::CallKind::Rwfunc
        && scanner::is_function_number(call.op.rsplit('/').next()?)
        && signature.params.iter().map(expected).eq(call.args.iter().map(ToString::to_string))
        && signature.returns.iter().map(expected).eq(instruction.writes.iter().cloned()))
        .then(|| call.call_name())
}

fn target(function: &ast::Func) -> Result<String, String> {
    let signature = &function.sig;
    let invalid = || format!("{}: expected each original key in order in a numbered call", name(function));
    if scanner::is_function_number(&signature.name) { return Err(invalid()); }
    if let [ast::Stmt::If(branch)] = function.body.as_slice() {
        let guard = branch.cond.as_ref().and_then(|condition| condition.expr.as_ref()).ok_or_else(invalid)?;
        let [argument] = guard.args.as_slice() else { return Err(invalid()) };
        if guard.op != "isnullptr" || !signature.params.iter().any(|parameter| parameter.optional && parameter.name == argument.val) {
            return Err(invalid());
        }
        let number = forwarded(&branch.else_, signature, None).ok_or_else(invalid)?;
        if forwarded(&branch.then_, signature, Some(&argument.val)).as_ref() != Some(&number) {
            return Err(invalid());
        }
        return Ok(number);
    }
    if signature.params.iter().chain(&signature.returns).any(|parameter| parameter.optional) {
        return Err(invalid());
    }
    forwarded(&function.body, signature, None).ok_or_else(invalid)
}

pub fn module(source: &str) -> Result<String, String> {
    let (language, _) = parser::parse_code(source)?;
    let first = language.funcs.first().ok_or("expected a language function")?;
    if scanner::is_function_number(&first.sig.name) { return Ok(first.pkg.clone()); }
    let number = target(first)?;
    Ok(number.rsplit_once('/').map_or("", |(module, _)| module).to_owned())
}

pub fn compile(library: &mut Kv, implementation: Option<&str>, languages: &[impl AsRef<str>]) -> Result<Vec<String>, String> {
    let (mut file, mut diagnostics) = implementation.map(|source| parser::parse_in_library(source, Some(library)))
        .transpose()?.unwrap_or_default();
    let mut numbers = HashMap::new();
    for (index, function) in file.funcs.iter().enumerate().filter(|(_, function)| function.declaration.is_some()) {
        if !scanner::is_function_number(&function.sig.name) {
            return Err(format!("{}: standard library implementations require a positive number", name(function)));
        }
        numbers.insert(name(function), index);
    }
    let mut bindings = HashMap::new();
    for source in languages {
        let (language, errors) = parser::parse_in_library(source.as_ref(), Some(library))?;
        if let Some(error) = errors.iter().find(|error| !error.warn && !error.info) { return Err(error.string()); }
        diagnostics.extend(errors);
        if !language.types.is_empty() || !language.structs.is_empty()
            || !language.init_body.is_empty() || !language.top_level_calls.is_empty()
        {
            return Err("a language file may only define forwarding functions".into());
        }
        let declaration = code::declarations(source.as_ref());
        let mut bound = HashSet::new();
        for function in language.funcs {
            let number = target(&function)?;
            let alias = name(&function);
            if !numbers.contains_key(&number) {
                if implementation.is_some() || library.langtype_of(&format!("/lib/{number}/")) != kvkind::KIND_RWFUNC {
                    continue;
                }
                numbers.insert(number.clone(), file.funcs.len());
                file.funcs.push(code::checked_declaration(library, &number)?);
            }
            let original = &file.funcs[numbers[&number]];
            if function.architecture != original.architecture || !code::same_parameters(&function.sig, &original.sig) {
                return Err(format!("{alias}: signature or target differs from {number}"));
            }
            if !bound.insert(number.clone()) { return Err(format!("{number}: duplicate translation")); }
            if let Some((previous, _)) = bindings.get(&alias) {
                if previous != &number { return Err(format!("{alias}: refers to both {previous} and {number}")); }
                continue;
            }
            let text = declaration(&function).ok_or_else(|| format!("{alias}: expected a function declaration"))?;
            let previous = library.get_one(&keytree::lib_source(&keytree::lib_symbol(&alias)));
            if previous.is_empty() || kvkind::body(&previous) == text.as_bytes() {
                file.funcs.push(function);
            }
            bindings.insert(alias, (number, text));
        }
        if let Some((missing, _)) = numbers.iter().find(|(number, _)| !bound.contains(*number)) {
            return Err(format!("{missing}: missing translation"));
        }
    }
    if bindings.is_empty() { return Err("no matching standard library functions".into()); }
    let mut checked = code::analyze_unit(file, diagnostics, Some(library))?;
    let functions: HashMap<_, _> = checked.functions().map(|function| (name(function), function)).collect();
    for (alias, (number, _)) in &bindings {
        let stored;
        let wrapper = match functions.get(alias) {
            Some(wrapper) => *wrapper,
            None => {
                stored = code::checked_function(library, alias)?;
                if &target(&stored)? != number { return Err(format!("{alias}: already defined")); }
                &stored
            }
        };
        let original = functions[number];
        if wrapper.architecture != original.architecture || !code::same_parameters(&wrapper.sig, &original.sig) {
            return Err(format!("{alias}: inferred parameter effects differ from {number}"));
        }
    }
    if implementation.is_none() {
        checked.retain_functions(|function| bindings.contains_key(&name(function)));
    }
    let original = implementation.map(code::declarations);
    code::write_checked(library, &checked, |function| match bindings.get(&name(function)) {
        Some((_, text)) => Some(*text),
        None => original.as_ref().and_then(|source| source(function)),
    })
}
