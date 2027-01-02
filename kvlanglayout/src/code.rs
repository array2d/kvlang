use crate::scanner::Pos;
use crate::symbol;
use std::collections::HashMap;

use super::ast::{
    self, Expr, Func, FuncSig, Instruction, Param, ScopeStmt, Stmt, StructDecl,
};
use super::ffi::Kv;
use super::{builtin, crash_resume, ffi, keytree, kvkind, lower, parser};

pub fn init_dirs(kv: &mut Kv) -> Result<(), String> {
    kv.mkindex("/device/")?;
    kv.mkindex("/lib/")?;
    kv.mkindex("/vthread/")?;
    if kv.get_one("/vthread/‥nextvid").is_empty() {
        ffi::xvalue_to_wire(kv, "/vthread/‥nextvid", "uint64", &1u64.to_le_bytes())?;
    }
    Ok(())
}

pub fn compile(kv: &mut Kv, src: &str) -> Result<Vec<String>, String> {
    compile_with(kv, src, |_| Ok(()))
}

pub fn compile_with(kv: &mut Kv, src: &str, validate: impl FnOnce(&ast::File) -> Result<(), String>) -> Result<Vec<String>, String> {
    let checked = analyze_file(src, Some(kv))?;
    validate(&checked.file)?;
    write_checked(kv, &checked, declarations(src))
}

pub(crate) fn declarations<'source>(src: &'source str) -> impl Fn(&Func) -> Option<&'source str> {
    let lines: Vec<_> = std::iter::once(0).chain(src.match_indices('\n').map(|(index, _)| index + 1)).collect();
    let offset = move |position: Pos| lines[position.line as usize - 1] + position.col as usize - 1;
    move |function| function.declaration.map(|(start, end)| &src[offset(start)..=offset(end)])
}

pub(crate) fn write_checked<'source>(
    kv: &mut Kv, checked: &CheckedFile, source: impl Fn(&Func) -> Option<&'source str>,
) -> Result<Vec<String>, String> {
    let file = &checked.file;

    let mut inits: Vec<String> = Vec::new();
    for declaration in &file.types {
        let path = keytree::lib_func(&declaration.pkg, &declaration.name);
        let parent = format!("\0{}\0", declaration.parent);
        if kv.get_one(&path).is_empty() {
            ffi::xvalue_to_wire(kv, &path, kvkind::KIND_DEF_LANGTYPE, parent.as_bytes())?;
        }
    }
    for decl in &file.structs {
        write_struct_decl(kv, decl)?;
    }
    for a in checked.funcs.iter().chain(&checked.top_init) {
        write_func(kv, a, &checked.structs, source(&a.func))?;
        if a.is_init {
            inits.push(init_fn_name(&a.pkg));
        }
    }
    Ok(inits)
}

pub struct AnalyzedFunc {
    pkg: String,
    func: Func,
    declared: HashMap<String, String>,
    type_sets: HashMap<String, Vec<String>>,
    stable: HashMap<String, String>,
    seq: Vec<Instruction>,
    labels: HashMap<String, i32>,
    is_init: bool,
    crash_resume: Option<crash_resume::Resumability>,
    slot_types: Vec<Vec<String>>,
    slots: HashMap<String, String>,
    string_literals: HashMap<(usize, usize), String>,
    literal_bodies: HashMap<usize, (String, Vec<u8>)>,
    local_types: LocalTypes,
}

pub struct CheckedFile {
    file: ast::File,
    structs: lower::StructTable,
    funcs: Vec<AnalyzedFunc>,
    top_init: Option<AnalyzedFunc>,
}

impl CheckedFile {
    pub(crate) fn functions(&self) -> impl Iterator<Item = &Func> {
        self.funcs.iter().map(|analyzed| &analyzed.func)
    }

    pub(crate) fn retain_functions(&mut self, keep: impl Fn(&Func) -> bool) {
        self.funcs.retain(|analyzed| keep(&analyzed.func));
    }
}

fn refuse_with_diagnostics(diags: &[crate::scanner::Diagnostic], stage: &str) -> String {
    for d in diags {
        eprintln!("{}", d.string());
    }
    let first = diags
        .iter()
        .find(|d| !d.warn && !d.info)
        .map(|d| d.string())
        .unwrap_or_else(|| stage.to_string());
    let errors = diags.iter().filter(|d| !d.warn && !d.info).count();
    if errors > 1 {
        format!(
            "{stage}: error-level diagnostics — refusing to load ({first}; and {} more)",
            errors - 1
        )
    } else {
        format!("{stage}: error-level diagnostics — refusing to load ({first})")
    }
}

pub enum StoreCallee {
    Rwfunc(FuncSig),
    DefRwkernel(FuncSig),
}

pub fn store_callee(kv: &Kv, op: &str) -> Option<StoreCallee> {
    let name = op.strip_prefix("/lib/").unwrap_or(op);
    if name.is_empty() {
        return None;
    }
    let dir = format!("/lib/{name}/");
    let anchor = kv.get_one(&keytree::lib_rwfunc_anchor(&dir));
    if !anchor.is_empty() {
        if kvkind::body(&anchor).get(4) == Some(&kvkind::INITIALIZER) {
            return None;
        }
        let (nr, nw, dynamic) = kvkind::counts(&anchor);
        let sig = reconstruct_sig(kv, &dir, name, nr, nw, dynamic);
        return Some(StoreCallee::Rwfunc(sig));
    }
    let decl = keytree::lib_symbol(name);
    let value = kv.get_one(&decl);
    if ffi::wire_langtype(&value).as_deref() == Some(kvkind::KIND_DEF_RWKERNEL) {
        let (nr, nw, dynamic) = kvkind::counts(&value);
        let signature = reconstruct_sig(kv, &dir, name, nr, nw, dynamic);
        return Some(StoreCallee::DefRwkernel(signature));
    }
    None
}

enum Definition {
    Rwfunc(usize),
    Initializer,
    Structure,
    Type,
}

type UnitNames = std::collections::BTreeMap<String, Definition>;

pub fn same_parameters(left: &FuncSig, right: &FuncSig) -> bool {
    fn binding(parameter: &Param) -> (&str, &str, ast::PathScope, bool, u8, Option<&str>) {
        (&parameter.by_ref, &parameter.ty, parameter.scope, parameter.optional, kvkind::effect_flags(parameter), parameter.fixed_path())
    }
    left.params.iter().map(binding).eq(right.params.iter().map(binding))
        && left.returns.iter().map(binding).eq(right.returns.iter().map(binding))
}

fn unit_names(file: &ast::File, store: Option<&Kv>) -> Result<UnitNames, String> {
    let mut names = UnitNames::new();
    let mut define = |package: &str, name: &str, definition| -> Result<(), String> {
        use std::collections::btree_map::Entry;
        match names.entry(keytree::qualified_name(package, name)) {
            Entry::Occupied(entry) => return Err(format!("{}: duplicate definition", entry.key())),
            Entry::Vacant(entry) => entry.insert(definition),
        };
        Ok(())
    };
    if !file.init_body.is_empty() || !file.top_level_calls.is_empty() {
        define("", "init", Definition::Initializer)?;
    }
    for (index, function) in file.funcs.iter().enumerate() {
        let role = if function.declaration.is_none() { Definition::Initializer } else { Definition::Rwfunc(index) };
        define(&function.pkg, &function.sig.name, role)?;
    }
    for declaration in &file.types {
        define(&declaration.pkg, &declaration.name, Definition::Type)?;
    }
    for structure in &file.structs {
        define(&structure.pkg, structure.name.trim_end_matches('/'), Definition::Structure)?;
    }
    if names.is_empty() { return Err("no executable code found".to_string()); }
    check_library_names(store, names.iter().map(|(name, definition)| {
        let kind = match definition {
            Definition::Initializer | Definition::Rwfunc(_) => kvkind::KIND_RWFUNC,
            Definition::Structure => kvkind::KIND_DEF_STRUCT,
            Definition::Type => kvkind::KIND_DEF_LANGTYPE,
        };
        (keytree::lib_symbol(name), kind)
    }))?;
    Ok(names)
}

struct Externals<'a> {
    store: Option<&'a Kv>,
    cache: HashMap<String, Option<StoreCallee>>,
    structures: lower::StructTable,
    parents: HashMap<String, String>,
}

pub(crate) fn stored_parent(store: Option<&Kv>, name: &str) -> Option<String> {
    let wire = store?.get_one(&keytree::lib_symbol(name));
    if ffi::wire_langtype(&wire).as_deref() != Some(kvkind::KIND_DEF_LANGTYPE) { return None; }
    Some(kvkind::def_param_full(&wire)?.ty)
}

impl Externals<'_> {
    fn parent(&self, name: &str) -> Option<String> {
        self.parents.get(name).cloned().or_else(|| stored_parent(self.store, name))
    }

    fn order_types(&self, declarations: &mut Vec<ast::TypeDecl>) -> Result<(), String> {
        let names: Vec<_> = declarations.iter().map(ast::TypeDecl::qualified_name).collect();
        let mut pending: HashMap<_, _> = names.iter().zip(declarations.drain(..)).collect();
        let mut ready = std::collections::HashSet::new();
        for name in &names {
            let start = declarations.len();
            let mut current = name;
            while let Some(declaration) = pending.remove(current) {
                let parent = &self.parents[current];
                if let Some(format) = builtin::float_format(current) {
                    let expected = format!("[{}]bit", format.width);
                    if parent != &expected { return Err(format!("def {current} 必须直接继承 {expected}")); }
                }
                if let Some(existing) = stored_parent(self.store, current) {
                    if existing != *parent {
                        return Err(format!("{current} 已继承 {existing}，不能改为 {parent}"));
                    }
                }
                declarations.push(declaration);
                current = parent;
            }
            if !ready.contains(current) {
                if self.parents.contains_key(current) {
                    return Err(format!("def {name}: 循环继承 {current}"));
                }
                crate::langtype::representation(current, |name| self.parent(name), |_| {})
                    .map_err(|error| format!("def {name}: {error}"))?;
            }
            let branch = &mut declarations[start..];
            branch.reverse();
            ready.extend(branch.iter().map(ast::TypeDecl::qualified_name));
        }
        Ok(())
    }

    fn resolve_structure(&mut self, ty: &str, unit: &UnitNames) -> Result<(), String> {
        if let Some(value) = lower::container_value(ty) {
            return self.resolve_structure(&value, unit);
        }
        let path = ty.trim_start_matches(['*', '@']).trim_end_matches("...");
        if !path.starts_with('/') || self.structures.contains_key(path) {
            return Ok(());
        }
        if path.strip_prefix("/lib/").is_some_and(|name| unit.contains_key(name.trim_end_matches('/'))) {
            return Err(format!("{path} 不是结构体原型"));
        }
        let Some(store) = self.store else { return Ok(()) };
        if store.langtype_of(path) != kvkind::KIND_DEF_STRUCT {
            return Err(format!("{path} 不是结构体原型"));
        }
        let fields = store.list(path, false, true).into_iter().map(|name| {
            let ty = store.langtype_of(&format!("{path}{name}"));
            (name, ty)
        }).collect::<HashMap<_, _>>();
        let children: Vec<_> = fields.values().filter(|ty| ty.contains("/lib/")).cloned().collect();
        self.structures.insert(path.to_owned(), fields);
        for child in children {
            self.resolve_structure(&child, unit)?;
        }
        Ok(())
    }

    fn resolve_function(&mut self, function: &mut Func, unit: &UnitNames) -> Result<(), String> {
        for parameter in function.sig.params.iter().chain(&function.sig.returns) {
            self.resolve_structure(&parameter.ty, unit)?;
        }
        let diagnostics = lower::check_key_types(Some(&function.sig), &function.body, &self.structures);
        if !diagnostics.is_empty() {
            return Err(refuse_with_diagnostics(&diagnostics, "type"));
        }
        resolve_source_instruction_body(&mut function.body, &mut 0, unit, self)
    }

    fn add_signatures(&self, signatures: &mut lower::SigTable) {
        for (name, callee) in &self.cache {
            if let Some(StoreCallee::DefRwkernel(signature) | StoreCallee::Rwfunc(signature)) = callee {
                signatures.entry(name.clone()).or_insert_with(|| signature.clone());
            }
        }
    }

    fn get(&mut self, name: &str) -> Option<&StoreCallee> {
        if !self.cache.contains_key(name) {
            let found = self.store.and_then(|kv| store_callee(kv, name));
            self.cache.insert(name.to_string(), found);
        }
        self.cache.get(name).and_then(Option::as_ref)
    }
}

fn read_only_wrapper(external: &mut Externals, unit: &UnitNames, name: &str) -> Option<crash_resume::OpSpec> {
    let store = external.store?;
    let mut visited = std::collections::HashSet::new();
    let mut current = name.to_owned();
    while !unit.contains_key(&current) && visited.insert(current.clone()) {
        let StoreCallee::Rwfunc(signature) = external.get(&current)? else { return None };
        if !signature.returns.is_empty() || signature.params.iter().any(|parameter| parameter.fixed_path().is_some()) {
            return None;
        }
        let table = store.coordinates(&keytree::lib_text_dir(&keytree::lib_symbol(&current))).ok()?;
        let end = table.read(2, 0);
        if ffi::wire_langtype(&end)? != kvkind::KIND_RWKERNEL || kvkind::rwkernel_sig(&end) != "_return" {
            return None;
        }
        let call = table.read(1, 0);
        match ffi::wire_langtype(&call)?.as_str() {
            kvkind::KIND_RWFUNC => current = kvkind::rwkernel_sig(&call),
            kvkind::KIND_RWKERNEL => {
                let source = symbol::rwkernel_instruction_unprefixed_name(&kvkind::rwkernel_sig(&call))?;
                let effect = crash_resume::op_spec(&source)?;
                return (effect.store == crash_resume::Store::Untouched && !effect.heap_write).then_some(effect);
            }
            _ => return None,
        }
    }
    None
}

fn step_callee(op: &str, unit: &UnitNames, external: &mut Externals) -> crash_resume::Callee {
    use crash_resume::Callee;
    if matches!(op, "" | "goto" | "branch" | "return") {
        return Callee::None;
    }
    if let Some(name) = op.strip_prefix("/lib/") {
        return match unit.get(name) {
            Some(Definition::Rwfunc(index)) => Callee::Unit(*index),
            _ => read_only_wrapper(external, unit, name).map_or_else(|| Callee::Store(name.to_owned()), Callee::Op),
        };
    }
    match crash_resume::op_spec(op) {
        Some(specification) => Callee::Op(specification),
        None => Callee::Unverified(symbol::rwkernel_instruction_prefixed_name(op)),
    }
}

fn physical_local(name: &str) -> &str {
    name.split_once('<').map_or(name, |(local, _)| local)
}

fn local_slot_types(a: &AnalyzedFunc) -> HashMap<String, String> {
    let mut types = HashMap::new();
    for (instruction, slot_types) in a.seq.iter().zip(&a.slot_types) {
        let allocates = instruction.expr.as_ref()
            .and_then(|expression| crash_resume::op_spec(&expression.op))
            .is_some_and(|effect| effect.store == crash_resume::Store::Create);
        for (name, kind) in instruction.writes.iter().zip(slot_types) {
            if kind.is_empty() || !lower::slot_is_plain_name(name) {
                continue;
            }
            let (initial_type, created) = types.entry(physical_local(name).to_owned()).or_insert_with(|| (kind.clone(), allocates));
            if initial_type != kind || (allocates && !*created) {
                initial_type.clear();
            }
        }
    }
    types.into_iter().map(|(name, (kind, _))| (name, kind)).collect()
}

fn crash_resume_input(
    a: &AnalyzedFunc,
    unit: &UnitNames,
    external: &mut Externals,
) -> crash_resume::FunctionInput {
    let sig = &a.func.sig;
    let param = |p: &Param| crash_resume::ParamInfo {
        name: p.name.clone(),
        reads_output: p.reads_output(),
        value: !p.by_ref.contains('@') && (p.by_ref.len() >= 2 || crash_resume::value_type(&p.ty)),
    };
    crash_resume::FunctionInput {
        name: sig.name.clone(),
        reads: sig.params.iter().map(param).collect(),
        writes: sig.returns.iter().map(param).collect(),
        steps: a
            .seq
            .iter()
            .zip(&a.slot_types)
            .map(|(inst, slot_types)| {
                let (op, mut reads) = inst.flat();
                if inst.operand_kind.starts_with('*') {
                    reads[0] = inst.expr.as_ref().unwrap().val.clone();
                }
                if !a.local_types.is_empty() {
                    for slot in &mut reads {
                        if !slot.starts_with('"') { slot.truncate(physical_local(slot).len()); }
                    }
                }
                let sem = symbol::semantic_rwkernel_name(&op);
                let callee = step_callee(&sem, unit, external);
                crash_resume::StepInput {
                    op: sem,
                    reads,
                    writes: inst.writes.iter().map(|name| physical_local(name).to_owned()).collect(),
                    write_types: slot_types.clone(),
                    callee,
                }
            })
            .collect(),
        label_starts: a
            .labels
            .values()
            .map(|&start| (start.max(1) - 1) as usize)
            .collect(),
        local_types: local_slot_types(a),
    }
}

fn resolve_position(base: Expr, segments: impl IntoIterator<Item = Expr>) -> Expr {
    let mut keys = segments.into_iter().peekable();
    let mut prefix = vec![base];
    while let Some(field) = keys.next_if(|key| key.quote != 0) {
        prefix.push(field);
    }
    let group = if prefix.len() == 1 {
        prefix.pop().unwrap()
    } else {
        prefix.last_mut().unwrap().val.push('/');
        ast::call(ast::MEMBER_READ_OP, prefix)
    };
    keys.fold(group, |parent, mut key| {
        if key.val.ends_with('/') {
            key.val.pop();
        }
        ast::call("kvlang/resolvekey", vec![parent, key])
    })
}

fn resolve_source_instruction_names(
    expression: &mut Expr,
    needs_result: bool,
    unit: &UnitNames,
    external: &mut Externals,
) -> Result<(), String> {
    for argument in &mut expression.args {
        resolve_source_instruction_names(argument, true, unit, external)?;
    }
    if expression.op == ast::MEMBER_READ_OP
        && expression.args.iter().skip(1).any(|key| key.quote == 0 && key.lit == ast::LitKind::LitNone)
    {
        let mut parts = std::mem::take(&mut expression.args).into_iter();
        let position = resolve_position(parts.next().unwrap(), parts);
        *expression = ast::call(ast::DEREF_OP, vec![position]);
        return Ok(());
    }
    let name = expression.op.as_str();
    match expression.call_kind {
        ast::CallKind::Syntax if name == ast::ABSOLUTE_STACK_KEY_OP && expression.args[0].op == ast::DEREF_OP => {
            *expression = expression.args[0].args.remove(0);
        }
        ast::CallKind::Syntax if name == "struct/new" => {
            external.resolve_structure(&expression.args[0].val, unit)?;
        }
        ast::CallKind::Syntax => {}
        ast::CallKind::Rwkernel => {
            let registered = matches!(external.get(name), Some(StoreCallee::DefRwkernel(_)));
            if needs_result && external.store.is_some() && !registered {
                return Err(format!("{name} 绑定写参或用作值前须先登记读写码签名 /lib/{name}/.param/"));
            }
            expression.op = symbol::rwkernel_instruction_unprefixed_name(name).unwrap();
        }
        ast::CallKind::Rwfunc => {
            match unit.get(name) {
                Some(Definition::Initializer) => return Err(format!("{name} 是初始化入口，不能作为普通函数调用")),
                Some(Definition::Type) => return Err(format!("{name} 是类型，不能作为普通函数调用")),
                Some(Definition::Structure) => return Err(format!("{name}/ 是结构体，不能作为普通函数调用")),
                None if external.store.is_some() && !matches!(external.get(name), Some(StoreCallee::Rwfunc(_))) =>
                    return Err(undefined_call(name)),
                _ => {}
            }
            expression.op = format!("/lib/{name}");
        }
    }
    Ok(())
}

fn resolve_source_instruction_body(
    body: &mut Vec<Stmt>,
    positions: &mut usize,
    unit: &UnitNames,
    external: &mut Externals,
) -> Result<(), String> {
    let resolve = |instruction: &mut Instruction, needs_result: bool, external: &mut Externals| {
        for ty in &instruction.write_types {
            external.resolve_structure(ty, unit)?;
        }
        instruction.expr.as_mut().map_or(Ok(()), |expression| {
            resolve_source_instruction_names(expression, needs_result, unit, external)
                .map_err(|error| format!("{}:{}: {error}", instruction.pos.line, instruction.pos.col))
        })
    };
    for mut statement in std::mem::take(body) {
        match &mut statement {
            Stmt::Instruction(instruction) => {
                resolve(instruction, !instruction.writes.is_empty(), external)?;
                for target in &mut instruction.writes {
                    let Some(index) = target.find("/{") else { continue };
                    let start = if target.starts_with('/') { index } else { target.find('/').unwrap() };
                    let base = ast::leaf(&target[..=start]);
                    let segments = target[start + 1..].trim_end_matches('/').split('/').map(|field| {
                        match field.strip_prefix('{').and_then(|key| key.strip_suffix('}')) {
                            Some(key) => ast::leaf(key),
                            None => ast::str_lit(field),
                        }
                    });
                    *positions += 1;
                    let name = format!("_p{positions}");
                    body.push(Stmt::Instruction(Instruction {
                        pos: instruction.pos,
                        expr: Some(resolve_position(base, segments)),
                        writes: vec![name.clone()],
                        ..Instruction::default()
                    }));
                    *target = format!("*{name}");
                }
            }
            Stmt::If(branch) => {
                if let Some(condition) = &mut branch.cond {
                    resolve(condition, true, external)?;
                }
                resolve_source_instruction_body(&mut branch.then_, positions, unit, external)?;
                resolve_source_instruction_body(&mut branch.else_, positions, unit, external)?;
            }
            Stmt::While(loop_statement) => {
                if let Some(condition) = &mut loop_statement.cond {
                    resolve(condition, true, external)?;
                }
                resolve_source_instruction_body(&mut loop_statement.body, positions, unit, external)?;
            }
            Stmt::For(loop_statement) => {
                resolve_source_instruction_names(&mut loop_statement.iter, true, unit, external)?;
                resolve_source_instruction_body(&mut loop_statement.body, positions, unit, external)?;
            }
            Stmt::Scope(scope) => resolve_source_instruction_body(&mut scope.body, positions, unit, external)?,
            Stmt::Break(_) | Stmt::Continue(_) => {}
        }
        body.push(statement);
    }
    Ok(())
}

pub fn check_library_names(
    store: Option<&Kv>,
    definitions: impl IntoIterator<Item = (String, &'static str)>,
) -> Result<(), String> {
    let mut names = HashMap::new();
    for (key, kind) in definitions {
        if key == "/lib/vthread/_abskey" || key == "/lib/vthread/abskey" {
            return Err(format!("{key} 是栈取址指令的保留名称"));
        }
        if matches!(key.as_str(), "/lib/xvalue/_setlangtype" | "/lib/xvalue/setlangtype") {
            return Err(format!("{key} 是原地重解释指令的保留名称"));
        }
        let mut path = key.as_str();
        let mut role = kind;
        while path != keytree::LIB_ROOT {
            let address = if matches!(role, kvkind::KIND_DEF_RWKERNEL | kvkind::KIND_DEF_LANGTYPE) { path.to_owned() } else { format!("{path}/") };
            if let Some(known) = names.insert(address.clone(), role) {
                if known != role {
                    return Err(format!("{path} 同时声明为 {known} 和 {role}"));
                }
                if role != "lib" {
                    return Err(format!("{path}: duplicate definition"));
                }
                break;
            }
            if let Some(kv) = store {
                let stored = kv.langtype_of(&address);
                let existing = match stored.as_str() {
                    _ if role == kvkind::KIND_DEF_LANGTYPE && matches!(kv.langtype_of(&format!("{path}/")).as_str(),
                        kvkind::KIND_DEF_STRUCT | kvkind::KIND_RWFUNC) => "rwfunc 或结构体",
                    _ if matches!(role, kvkind::KIND_DEF_STRUCT | kvkind::KIND_RWFUNC)
                        && kv.langtype_of(path) == kvkind::KIND_DEF_LANGTYPE => kvkind::KIND_DEF_LANGTYPE,
                    kind @ (kvkind::KIND_DEF_STRUCT | kvkind::KIND_RWFUNC | kvkind::KIND_DEF_RWKERNEL | kvkind::KIND_DEF_LANGTYPE) => kind,
                    kind if role == kvkind::KIND_DEF_LANGTYPE && !kind.is_empty() => kind,
                    _ if role != "lib" && address.ends_with('/') && !kv.list(&address, false, true).is_empty() => "lib",
                    _ => role,
                };
                if existing != role {
                    return Err(format!("{path} 已经是 {existing}，不能声明为 {role}"));
                }
            }
            path = path.rsplit_once('/').unwrap().0;
            role = "lib";
        }
    }
    Ok(())
}

fn order_structures(declarations: &mut [StructDecl], structures: &lower::StructTable) -> Result<(), String> {
    let mut depth = HashMap::new();
    while depth.len() < structures.len() {
        let previous = depth.len();
        for (name, fields) in structures {
            if depth.contains_key(name) { continue; }
            let values = fields.values().filter(|field| structures.contains_key(*field));
            if values.clone().all(|field| depth.contains_key(field)) {
                let level = values.map(|field| depth[field] + 1).max().unwrap_or(0);
                depth.insert(name, level);
            }
        }
        if previous == depth.len() {
            let mut pending: Vec<_> = structures.keys().filter(|name| !depth.contains_key(*name)).collect();
            pending.sort();
            return Err(format!("结构体按值循环包含，无法生成原型 {pending:?}"));
        }
    }
    declarations.sort_by_cached_key(|declaration| depth[&keytree::lib_func(&declaration.pkg, &declaration.name)]);
    Ok(())
}

fn analyze_file(
    src: &str,
    store: Option<&Kv>,
) -> Result<CheckedFile, String> {
    let (file, diags) = parser::parse_in_library(src, store)?;
    analyze_unit(file, diags, store)
}

pub(crate) fn analyze_unit(
    mut file: ast::File, mut diags: Vec<crate::Diagnostic>, store: Option<&Kv>,
) -> Result<CheckedFile, String> {
    if parser::has_errors(&diags) {
        return Err(refuse_with_diagnostics(&diags, "parse"));
    }
    let unit = unit_names(&file, store)?;
    let structures = file.structs.iter().map(|declaration| {
        let fields = declaration.fields.iter().map(|field| (field.name.clone(), field.ty.clone())).collect();
        (keytree::lib_func(&declaration.pkg, &declaration.name), fields)
    }).collect();
    let mut ext = Externals {
        store,
        cache: HashMap::new(),
        structures,
        parents: file.types.iter().map(|declaration| (declaration.qualified_name(), declaration.parent.clone())).collect(),
    };
    ext.order_types(&mut file.types)?;
    for field in file.structs.iter_mut().flat_map(|declaration| &mut declaration.fields) {
        ext.resolve_structure(&field.ty, &unit)?;
        field.body = lower::field_body(&field.ty, field.default.as_ref(), |name| ext.parent(name))
            .map_err(|error| format!("struct field {:?}: {error}", field.name))?.into();
    }
    let mut normalized_functions = file.funcs.clone();
    for function in &mut normalized_functions {
        ext.resolve_function(function, &unit)?;
    }
    let mut body = file.init_body.clone();
    body.extend(file.top_level_calls.iter().cloned().map(Stmt::Instruction));
    diags.extend(lower::check_key_types(None, &body, &ext.structures));
    resolve_source_instruction_body(&mut body, &mut 0, &unit, &mut ext)?;
    let structs = std::mem::take(&mut ext.structures);
    order_structures(&mut file.structs, &structs)?;
    if parser::has_errors(&diags) {
        return Err(refuse_with_diagnostics(&diags, "parse"));
    }
    for d in &diags {
        eprintln!("{}", d.string());
    }
    let mut sigs: lower::SigTable = HashMap::new();
    for f in &file.funcs {
        let qual = keytree::qualified_name(&f.pkg, &f.sig.name);
        sigs.entry(qual).or_insert_with(|| f.sig.clone());
    }
    ext.add_signatures(&mut sigs);
    let mut funcs = analyze_functions(&file, &normalized_functions, &unit, &structs, &mut sigs, &mut ext)?;
    let mut top_init = None;
    if !body.is_empty() {
        let init_fn = Func {
            declaration: None,
            architecture: ast::DEFAULT_ARCHITECTURE.to_owned(),
            comments: Vec::new(),
            sig: super::ast::FuncSig {
                name: "init".to_string(),
                params: Vec::new(),
                returns: Vec::new(),
            },
            body,
            pkg: String::new(),
        };
        let analyzed = analyze_func(&init_fn, prepare(&init_fn, &structs, &sigs)?, &structs, &sigs, &mut ext)?;
        top_init = Some(analyzed);
    }
    let inputs: Vec<crash_resume::FunctionInput> = funcs
        .iter()
        .chain(top_init.iter())
        .map(|a| crash_resume_input(a, &unit, &mut ext))
        .collect();
    let verdicts = crash_resume::analyze_unit(&inputs);
    for (a, verdict) in funcs.iter_mut().chain(top_init.iter_mut()).zip(verdicts) {
        a.crash_resume = Some(verdict);
    }
    Ok(CheckedFile {
        file,
        structs,
        funcs,
        top_init,
    })
}

fn analyze_functions(
    source: &ast::File,
    functions: &[Func],
    unit: &UnitNames,
    structs: &lower::StructTable,
    sigs: &mut lower::SigTable,
    ext: &mut Externals,
) -> Result<Vec<AnalyzedFunc>, String> {
    let mut diagnostics = Vec::new();
    for function in functions { lower::check_for_shadowing(function, &mut diagnostics); }
    if parser::has_errors(&diagnostics) { return Err(refuse_with_diagnostics(&diagnostics, "type")); }
    let scopes = lower::check_parameter_unit(
        functions,
        &|name, write, index, signatures| {
            let name = name.strip_prefix("/lib/").unwrap_or(name);
            let signature = match unit.get(name) {
                Some(Definition::Rwfunc(target)) => &signatures[*target],
                _ => match ext.cache.get(name) {
                    Some(Some(StoreCallee::Rwfunc(signature))) => signature,
                    _ => return ast::PathScope::Value,
                },
            };
            let side = if write { &signature.returns } else { &signature.params };
            side.get(index).map_or(ast::PathScope::Value, |parameter| parameter.scope)
        },
    );
    let mut prepared = Vec::with_capacity(functions.len());
    for (function, (diagnostics, signature)) in functions.iter().zip(scopes) {
        if parser::has_errors(&diagnostics) { return Err(refuse_with_diagnostics(&diagnostics, "type")); }
        let mut lowered = prepare(function, structs, sigs)?;
        lowered.function.pkg.clone_from(&function.pkg);
        lowered.function.sig = signature;
        prepared.push(lowered);
    }
    crate::effects::infer(&mut prepared, sigs)?;
    let diagnostics = lower::check_call_bindings(source, sigs);
    if !diagnostics.is_empty() { return Err(refuse_with_diagnostics(&diagnostics, "type")); }
    functions.iter().zip(prepared).map(|(source, lowered)|
        analyze_func(source, lowered, structs, sigs, ext)
    ).collect()
}

fn parameter_coordinates(signature: &FuncSig) -> HashMap<String, String> {
    let mut slot_coord: HashMap<String, String> = HashMap::new();
    for (index, parameter) in signature.params.iter().enumerate() {
        slot_coord.insert(parameter.name.clone(), format!("*[0,-{}]", index + 1));
    }
    for (index, parameter) in signature.returns.iter().enumerate() {
        slot_coord.insert(parameter.name.clone(), format!("*[0,{}]", index + 1));
    }
    slot_coord
}

pub(crate) struct Prepared {
    pub function: Func,
    pub sequence: Vec<Instruction>,
    pub successors: Vec<[Option<usize>; 2]>,
    labels: HashMap<String, i32>,
}

fn prepare(function: &Func, structs: &lower::StructTable, signatures: &lower::SigTable) -> Result<Prepared, String> {
    let types = lower::infer_types(function, structs);
    let diagnostics = lower::check_container_subscript(function, &types);
    if !diagnostics.is_empty() { return Err(refuse_with_diagnostics(&diagnostics, "type")); }
    let mut function = lower::lower_func(function, structs, signatures, types)?;
    let mut sequence = Vec::new();
    let mut labels = HashMap::new();
    collect_insts(std::mem::take(&mut function.body), &mut sequence, &mut labels)
        .map_err(|error| format!("{}: {error}", function.sig.name))?;
    let rows = sequence.len();
    let mut successors = Vec::with_capacity(rows);
    for (row, instruction) in sequence.iter_mut().enumerate() {
        let (operation, reads) = instruction.flat();
        for (index, read) in reads.iter().enumerate() {
            if read.starts_with('"') || !read.ends_with("...") { continue; }
            let expression = instruction.expr.as_mut().unwrap();
            let name = instruction_name(expression, &operation);
            let source = function.sig.params.last().filter(|parameter| parameter.ty.ends_with("..."));
            if !source.is_some_and(|parameter| read == &format!("*{}...", parameter.name))
                || index + 1 != reads.len() || expression.call_kind == ast::CallKind::Syntax
                || !signatures.get(&name).is_some_and(|target| target.dynamic() && target.params.len() <= reads.len())
            {
                return Err(format!("{}:{}: {read} must forward the last variadic read to a variadic input of {name}",
                                   function.sig.name, instruction.pos.line));
            }
            expression.args[index] = ast::leaf(&read[..read.len() - 3]);
        }
        let mut next = [None, None];
        if !inst_is_terminator(instruction) && row + 1 < rows { next[0] = Some(row + 1); }
        for (index, &column) in jump_columns(&operation, reads.len())?.iter().enumerate() {
            next[index] = Some(resolve_label(&labels, &reads[column], &operation)? as usize - 1);
        }
        successors.push(next);
    }
    Ok(Prepared { function, sequence, labels, successors })
}

fn analyze_func(
    func: &Func,
    lowered: Prepared,
    structs: &lower::StructTable,
    sigs: &lower::SigTable,
    external: &mut Externals,
) -> Result<AnalyzedFunc, String> {
    let pkg = func.pkg.clone();
    let mut annotated = lower::declared_annotated_names(func);
    let Prepared { function: mut fn_, sequence: mut seq, labels, successors } = lowered;
    let mut slot_coord = parameter_coordinates(&fn_.sig);
    let local_types = specialize_local_types(
        &mut seq, &successors, fn_.declaration.is_some(), sigs, external, &mut slot_coord,
    ).map_err(|error| format!("{}: {error}", fn_.sig.name))?;
    fn_.body = seq.into_iter().map(Stmt::Instruction).collect();
    annotated.extend(slot_coord.iter().filter(|(_, name)| !name.starts_with('*')).map(|(alias, _)| alias.clone()));
    let type_map = lower::infer_types(&fn_, structs);
    let declared = lower::declared_langtypes_by_origin(&fn_);
    let type_sets = lower::infer_type_sets(&fn_, structs);
    lower::annotate_position_slot_types(&mut fn_, &type_map);
    let mut diags = lower::validate_writes(&fn_, &type_map, structs, &annotated);
    let mut stable = lower::stable_kinds(&fn_, &type_map, &declared);
    diags.extend(lower::specialize(
        &mut fn_, &type_map, &declared, &type_sets, &stable,
    ));
    if parser::has_errors(&diags) {
        return Err(refuse_with_diagnostics(&diags, "type"));
    }
    for d in &diags {
        eprintln!("{}", d.string());
    }
    let mut seq: Vec<_> = std::mem::take(&mut fn_.body).into_iter().map(|statement| {
        let Stmt::Instruction(instruction) = statement else { unreachable!() };
        instruction
    }).collect();
    let mut string_literals = HashMap::new();
    let mut literal_bodies = HashMap::new();
    let mut slot_types: Vec<Vec<String>> = Vec::with_capacity(seq.len());
    annotate_slot_types(
        &mut seq,
        &declared,
        &type_sets,
        &mut stable,
        sigs,
        structs,
        &slot_coord,
    );
    {
        let source_langtypes = lower::SourceLangtypes::new(&fn_.sig);
        let mut declared_source = source_langtypes.merged_under(&declared);
        for (name, kind) in &stable {
            if !kind.is_empty() && !kind.contains('|') {
                declared_source
                    .entry(name.clone())
                    .or_insert_with(|| kind.clone());
            }
        }
        let param_types: Vec<String> = fn_.sig.langtype_list();
        let mut param_langtype: HashMap<String, String> = HashMap::new();
        for (index, parameter) in fn_.sig.params.iter().enumerate() {
            param_langtype.insert(parameter.name.clone(), param_types[index].clone());
        }
        for (index, result) in fn_.sig.returns.iter().enumerate() {
            let offset = fn_.sig.num_reads() as usize + index;
            param_langtype.insert(result.name.clone(), param_types[offset].clone());
        }
        for (row, inst) in seq.iter().enumerate() {
            let mut bind_string = |column, kind: &str| {
                string_literals.entry((row, column)).or_insert_with(|| kind.to_owned());
            };
            let slot_type = |slot: &str| read_slot_type(
                slot, &param_langtype, &source_langtypes, &declared, &declared_source, &type_sets, structs, &stable,
            );
            let at = |error: String| format!("{}:{}: {}: {error}", inst.pos.line, inst.pos.col, fn_.sig.name);
            let mut outputs: Vec<String> = inst.writes.iter().enumerate().map(|(index, write)| {
                write_slot_type(inst, index, write, &param_langtype, &source_langtypes, &declared,
                                &declared_source, &type_sets, structs, &stable)
            }).collect();
            if let Some(literal) = typed_literal(inst, &outputs, external).map_err(at)? {
                literal_bodies.insert(row, literal);
            } else {
                check_call_arguments(inst, sigs, external, &mut bind_string, slot_type, &mut outputs).map_err(at)?;
            }
            let (_, reads) = inst.flat();
            for slot in reads.iter().chain(&inst.writes) {
                if slot_coord.contains_key(slot) || slot.starts_with('"') || slot == "_" { continue; }
                let Some((base, member)) = keytree::split_member(slot) else { continue };
                let address = param_slot(&slot_coord, base).trim_end_matches('/');
                let mut path = match address.strip_prefix("(*").and_then(|name| name.strip_suffix(')')) {
                    Some(name) => format!("*{name}/"),
                    None => format!("{address}/"),
                };
                let mut ty = slot_type(base);
                for segment in member.split_inclusive('/') {
                    if let Some(kind) = lower::container_key_type(&ty) {
                        path.push_str(&keytree::map_member_path(&kind, segment).map_err(at)?);
                        ty = lower::container_value(&ty).unwrap();
                        lower::check_group_name(&path, &ty).map_err(at)?;
                    } else {
                        path.push_str(segment);
                        if let Some(fields) = structs.get(ty.trim_start_matches('*')) {
                            ty = fields.get(segment).ok_or_else(|| {
                                format!("{}:{}: {}: {ty} 未定义字段 {segment}", inst.pos.line, inst.pos.col, fn_.sig.name)
                            })?.clone();
                        }
                    }
                }
                slot_coord.insert(slot.clone(), path);
            }
            slot_types.push(outputs);
        }
    }
    crate::effects::check_initializers(&seq, &slot_types, &successors, sigs)?;
    for inst in &seq {
        if func.declaration.is_some() && inst.operand_kind.starts_with('*') {
            return Err(format!(
                "{}:{}: rwfunc {}: 指针路径 {} 必须由调用者通过参数传入",
                inst.pos.line,
                inst.pos.col,
                func.sig.name,
                inst.expr.as_ref().unwrap()
            ));
        }
        let (op, reads) = inst.flat();
        if op.is_empty() {
            continue;
        }
        check_sub_arity(&op, reads.len(), inst.writes.len())
            .map_err(|e| format!("{}: {e}", fn_.sig.name))?;
    }
    Ok(AnalyzedFunc {
        is_init: func.sig.name == "init",
        pkg,
        func: fn_,
        declared,
        type_sets,
        stable,
        seq,
        labels,
        slot_types,
        slots: slot_coord,
        string_literals,
        literal_bodies,
        local_types,
        crash_resume: None,
    })
}

fn init_fn_name(pkg: &str) -> String {
    keytree::qualified_name(pkg, "init")
}

pub fn format(src: &str) -> Result<String, String> {
    let (file, diags) = parser::parse_code(src)?;
    for d in &diags {
        eprintln!("{}", d.string());
    }
    if parser::has_errors(&diags) {
        return Err("parse: error-level diagnostics — refusing to format".to_string());
    }
    Ok(file.format())
}

pub fn vet(src: &str) -> Result<(), String> {
    analyze_file(src, None).map(|_| ())
}

pub fn vet_with_store(kv: &mut Kv, src: &str) -> Result<(), String> {
    analyze_file(src, Some(kv)).map(|_| ())
}

pub fn printlib(kv: &mut Kv, lib: &str) -> String {
    let prefix = lib.trim_end_matches('/').to_string();
    let mut funcs: Vec<DumpFunc> = Vec::new();
    let mut decls: Vec<String> = Vec::new();
    if prefix == "/lib" {
        collect_funcs(kv, "/lib/", "", &mut funcs, &mut decls);
    } else if is_func_dir(kv, &format!("{prefix}/")) {
        let base = prefix.trim_start_matches("/lib/");
        let (package, name) = base.rsplit_once('/').unwrap_or(("", base));
        let (fpkg, name) = (package.to_string(), name.to_string());
        let dir = format!("{prefix}/");
        let text = reconstruct(kv, &dir, &name);
        let mut slots = Vec::new();
        collect_slots(kv, &dir, "", &mut slots);
        funcs.push(DumpFunc {
            pkg: fpkg,
            name,
            text,
            slots,
            dir,
        });
    } else {
        collect_funcs(kv, "/lib/", "", &mut funcs, &mut decls);
        let under = |dir: &str| {
            dir == prefix
                || dir.starts_with(&format!("{prefix}/"))
        };
        funcs.retain(|f| under(&f.dir));
        decls.retain(|d| {
            let path = d.split(' ').next().unwrap_or("");
            under(path)
        });
    }

    let mut root = DumpNode::default();
    for f in funcs {
        pkg_node(&mut root, &f.pkg).funcs.push(f);
    }
    let mut out = String::new();
    emit_node(&mut out, &root, "");
    for d in decls {
        out.push_str("// ");
        out.push_str(&d);
        out.push('\n');
    }
    out
}

struct DumpFunc {
    pkg: String,
    name: String,
    text: String,
    slots: Vec<String>,
    dir: String,
}

#[derive(Default)]
struct DumpNode {
    funcs: Vec<DumpFunc>,
    children: std::collections::BTreeMap<String, DumpNode>,
}

fn pkg_node<'a>(root: &'a mut DumpNode, pkg: &str) -> &'a mut DumpNode {
    if pkg.is_empty() {
        return root;
    }
    let mut cur = root;
    for seg in pkg.split('/') {
        cur = cur.children.entry(seg.to_string()).or_default();
    }
    cur
}

fn collect_rwkernel_declarations(kv: &Kv, key: &str, signature: &str, declarations: &mut Vec<String>) {
    let root = format!("{key}/.implementation/");
    let mut scopes = Vec::new();
    let mut pending = vec![String::new()];
    while let Some(prefix) = pending.pop() {
        for child in kv.list(&format!("{root}{prefix}"), false, false) {
            let Some(segment) = child.strip_suffix('/') else { continue };
            if ast::RWKERNEL_LANGUAGES.contains(&segment) {
                scopes.push(prefix.trim_end_matches('/').to_owned());
            } else {
                pending.push(format!("{prefix}{child}"));
            }
        }
    }
    if scopes.is_empty() {
        declarations.push(format!("{key} {signature}"));
    }
    scopes.sort();
    declarations.extend(scopes.iter().map(|scope| format!("{key} {signature}{}", ast::architecture_suffix(scope))));
}

const BINARY_GROUPS: [&str; 2] = ["cpu", "gpu"];

fn binary_leaf(name: &str) -> bool {
    !name.ends_with('/') && !name.starts_with('_')
}

fn collect_funcs(
    kv: &mut Kv,
    prefix: &str,
    pkg: &str,
    funcs: &mut Vec<DumpFunc>,
    decls: &mut Vec<String>,
) {
    let binaries = pkg.rsplit_once('/').is_some_and(|(owner, group)| {
        BINARY_GROUPS.contains(&group) && symbol::rwkernel_instruction_has_prefix(owner)
    });
    let children = kv.list(prefix, false, true).into_iter()
        .filter(|name| !(name.starts_with('.') || binaries && binary_leaf(name)))
        .map(|name| name.trim_end_matches('/').to_string())
        .collect::<std::collections::BTreeSet<_>>();
    for base in children {
        let sub_pkg = keytree::qualified_name(pkg, &base);
        let dir_sub = format!("{prefix}{base}/");
        let key = format!("{prefix}{base}");
        let v = kv.get_one(&key);
        let kind = ffi::wire_langtype(&v);
        if kind.as_deref() == Some(kvkind::KIND_DEF_LANGTYPE) {
            if let Some(parent) = kvkind::def_param_full(&v) {
                decls.push(format!("{key} def {sub_pkg} {}", parent.ty));
            }
        }
        if kv.langtype_of(&dir_sub) == kvkind::KIND_DEF_STRUCT {
            decls.push(format!("{dir_sub} def {sub_pkg}/"));
            let mut fields = Vec::new();
            collect_slots(kv, &dir_sub, "", &mut fields);
            decls.extend(fields.into_iter().map(|field| format!("{dir_sub}{field}")));
        } else if is_func_dir(kv, &dir_sub) {
            let (fpkg, name) = (pkg.to_string(), base);
            let text = reconstruct(kv, &dir_sub, &name);
            let mut slots = Vec::new();
            collect_slots(kv, &dir_sub, "", &mut slots);
            funcs.push(DumpFunc {
                pkg: fpkg,
                name,
                text,
                slots,
                dir: dir_sub,
            });
        } else if kind.as_deref() == Some(kvkind::KIND_DEF_RWKERNEL) {
            let (nr, nw, dynamic) = kvkind::counts(&v);
            let signature = reconstruct_sig(kv, &key, &sub_pkg, nr, nw, dynamic);
            collect_rwkernel_declarations(kv, &key, &signature.sig_string("def"), decls);
            let parameters = keytree::lib_parameter_dir(&key);
            let mut slots = Vec::new();
            collect_slots(kv, &parameters, "", &mut slots);
            decls.extend(slots.into_iter().map(|slot| format!("{parameters}{slot}")));
            collect_funcs(kv, &dir_sub, &sub_pkg, funcs, decls);
        } else if !kv.list(&dir_sub, false, true).is_empty() {
            collect_funcs(kv, &dir_sub, &sub_pkg, funcs, decls);
        } else {
            decls.push(format!(
                "{key} {}",
                sanitize(&kvkind::display(&v, kind.as_deref().unwrap_or_default()))
            ));
        }
    }
}

fn is_func_dir(kv: &mut Kv, dir: &str) -> bool {
    !kv.get_one(&keytree::lib_rwfunc_anchor(dir)).is_empty()
}

fn collect_slots(kv: &mut Kv, root: &str, prefix: &str, out: &mut Vec<String>) {
    for child in kv.list(&format!("{root}{prefix}"), false, true) {
        let path = format!("{prefix}{child}");
        if path == keytree::FUNCTION_SOURCE {
            continue;
        }
        let full = format!("{root}{path}");
        let kind = kv.langtype_of(&full);
        if !kind.is_empty() {
            let name = keytree::display_member(&child);
            out.push(format!("{prefix}{name} {}", sanitize(&kvkind::display(&kv.get_one(&full), &kind))));
        }
        if child.ends_with('/') {
            collect_slots(kv, root, &path, out);
        }
    }
}

fn sanitize(s: &str) -> String {
    s.replace('\n', " | ")
}

fn emit_node(out: &mut String, node: &DumpNode, indent: &str) {
    let mut funcs: Vec<&DumpFunc> = node.funcs.iter().collect();
    funcs.sort_by(|a, b| a.name.cmp(&b.name));
    for f in funcs {
        emit_func(out, f, indent);
    }
    for (name, child) in &node.children {
        ast::write_library_header(out, indent, name);
        emit_node(out, child, &format!("{indent}    "));
        out.push_str(indent);
        out.push_str("}\n");
    }
}

fn emit_func(out: &mut String, f: &DumpFunc, indent: &str) {
    for line in f.text.lines() {
        out.push_str(indent);
        out.push_str(line);
        out.push('\n');
    }
    out.push_str(indent);
    out.push_str("// ");
    out.push_str(&f.dir);
    out.push('\n');
    for s in &f.slots {
        out.push_str(indent);
        out.push_str("//   ");
        out.push_str(s);
        out.push('\n');
    }
    out.push('\n');
}


fn reconstruct(kv: &mut Kv, dir: &str, name: &str) -> String {
    let (nr, nw, dynamic) = kvkind::counts(&kv.get_one(&keytree::lib_rwfunc_anchor(dir)));
    let sig = reconstruct_sig(kv, dir, name, nr, nw, dynamic);
    let labels = read_labels(kv, dir);
    let insts = read_insts(kv, &keytree::lib_text_dir(dir));
    let body = build_body(kv, &insts, &labels);
    let target = kv.get_one(&keytree::lib_target(dir));
    Func {
        declaration: None,
        architecture: if target.is_empty() { ast::DEFAULT_ARCHITECTURE.to_owned() }
            else { std::str::from_utf8(kvkind::body(&target)).unwrap().to_owned() },
        comments: Vec::new(),
        sig,
        body,
        pkg: String::new(),
    }
    .full_text()
}

fn reconstruct_sig(kv: &Kv, dir: &str, name: &str, nr: i32, nw: i32, dynamic: bool) -> FuncSig {
    let parameters = kv.coordinates(&keytree::lib_parameter_dir(dir)).unwrap();
    let read_parameter = |column: i32| {
        let mut parameter = kvkind::def_param_full(&parameters.read(0, column))
            .unwrap_or_else(|| panic!("{dir}/.param/[0,{column}]: invalid parameter"));
        parameter.effect.get_or_insert_with(|| crate::effects::Effect::implicit(column < 0));
        parameter
    };
    let signature = FuncSig {
        name: name.to_string(),
        params: (1..=nr).map(|index| read_parameter(-index)).collect(),
        returns: (1..=nw).map(read_parameter).collect(),
    };
    assert_eq!(signature.dynamic(), dynamic, "{name}: inconsistent variadic parameter");
    signature
}

fn write_parameters(kv: &mut Kv, base: &str, signature: &FuncSig) -> Result<(), String> {
    let directory = keytree::lib_parameter_dir(base);
    for (end, _) in directory.match_indices('/').skip(2) {
        kv.mkindex(&directory[..=end])?;
    }
    let table = kv.coordinates(&directory)?;
    visit_parameters(signature, |key, kind, bytes| table.write(key, kind, bytes, None))
}

fn visit_parameters(
    signature: &FuncSig,
    mut emit: impl FnMut([i32; 2], &str, &[u8]) -> Result<(), String>,
) -> Result<(), String> {
    for (direction, parameters) in [(-1, &signature.params), (1, &signature.returns)] {
        for (index, parameter) in parameters.iter().enumerate() {
            let column = direction * (index as i32 + 1);
            emit([0, column], kvkind::KIND_DEF_LANGTYPE, &kvkind::parameter_body(parameter))?;
        }
    }
    Ok(())
}

fn read_labels(kv: &mut Kv, dir: &str) -> Vec<(i32, String)> {
    let ldir = format!(
        "{dir}{}{}/",
        keytree::RUNTIME_MEMBER_SEP,
        keytree::SEG_LABELS
    );
    let mut out: Vec<(i32, String)> = kv
        .list(&ldir, false, true)
        .into_iter()
        .filter(|c| !c.ends_with('/'))
        .filter(|c| !c.starts_with("__"))
        .filter_map(|c| {
            let key = format!("{ldir}{c}");
            let irseq: i32 = kvkind::plain(&kv.get_one(&key), &kv.langtype_of(&key))
                .parse()
                .ok()?;
            Some((irseq, c))
        })
        .collect();
    out.sort_by_key(|(irseq, _)| *irseq);
    out
}

struct RawInst {
    opcode: String,
    instruction: bool,
    reads: Vec<Operand>,
    writes: Vec<String>,
    write_types: Vec<String>,
}

enum Operand {
    Ref(String),
    Str(String),
    Lit(String),
}

fn read_insts(kv: &Kv, dir: &str) -> Vec<RawInst> {
    let table = kv.coordinates(dir).unwrap();
    let mut out = Vec::new();
    let mut n = 1;
    loop {
        let op = table.read(n, 0);
        if op.is_empty() {
            break;
        }
        let opcode = kvkind::rwkernel_sig(&op);
        let mut reads = Vec::new();
        let mut j = 1;
        loop {
            let d = table.read(n, -j);
            if d.is_empty() {
                break;
            }
            reads.push(operand_from_wire(&d, &ffi::wire_langtype(&d).unwrap()));
            j += 1;
        }
        if kvkind::body(&op)[4] & kvkind::FORWARD_READS != 0 {
            let Some(Operand::Ref(name)) = reads.last_mut() else { panic!("missing forwarded parameter") };
            name.push_str("...");
        }
        let mut writes = Vec::new();
        let mut wtypes = Vec::new();
        let mut j = 1;
        loop {
            let d = table.read(n, j);
            if d.is_empty() {
                break;
            }
            let (w, ty) = kvkind::write_slot_name(&d);
            writes.push(w);
            wtypes.push(ty);
            j += 1;
        }
        out.push(RawInst {
            opcode,
            instruction: ffi::wire_langtype(&op).as_deref() == Some(kvkind::KIND_RWKERNEL),
            reads,
            writes,
            write_types: wtypes,
        });
        n += 1;
    }
    out
}

fn operand_from_wire(data: &[u8], lt: &str) -> Operand {
    let k = kvkind::kind(data, lt);
    if kvkind::is_ptr(data, lt) {
        match kvkind::ptr_target(data) {
            Some(path) => Operand::Str(path),
            None => Operand::Lit("None".to_string()),
        }
    } else if kvkind::body(data).is_empty() && lt.is_empty() {
        Operand::Lit("None".to_string())
    } else if matches!(k.as_str(), "rwkernel" | "rwfunc" | "def rwkernel") {
        Operand::Ref(kvkind::rwkernel_sig(data))
    } else if kvkind::is_char_kind(&k) {
        Operand::Str(kvkind::plain(data, lt))
    } else {
        Operand::Lit(kvkind::plain(data, lt))
    }
}

fn operand_expr(o: &Operand) -> Expr {
    match o {
        Operand::Ref(s) | Operand::Lit(s) => ast::leaf(s),
        Operand::Str(s) => ast::str_lit(s),
    }
}

fn label_leaf(o: &Operand, by_irseq: &HashMap<i32, String>) -> Expr {
    if let Operand::Lit(s) = o {
        if let Ok(n) = s.parse::<i32>() {
            if let Some(l) = by_irseq.get(&n) {
                return ast::leaf(l);
            }
        }
    }
    operand_expr(o)
}

fn build_body(kv: &Kv, insts: &[RawInst], labels: &[(i32, String)]) -> Vec<Stmt> {
    let by_irseq: HashMap<i32, String> = labels.iter().map(|(i, l)| (*i, l.clone())).collect();
    let total = insts.len() as i32;
    for (bi, (start, label)) in labels.iter().enumerate() {
        assert!(
            (1..=total).contains(start),
            "label {label:?} 的 irseq {start} 超出指令范围 1..={total}"
        );
        if let Some((next, _)) = labels.get(bi + 1) {
            assert!(
                start < next,
                "label {label:?} 的 irseq {start} 不小于其后 label 的 {next}（倒序或重复）"
            );
        }
    }
    let first = labels.first().map(|(i, _)| *i).unwrap_or(total + 1);
    let inst_stmt = |i: i32| {
        assert!(
            (1..=total).contains(&i),
            "指令下标 {i} 超出范围 1..={total}"
        );
        Stmt::Instruction(build_inst(kv, &insts[i as usize - 1], &by_irseq))
    };
    let mut body: Vec<Stmt> = (1..first).map(inst_stmt).collect();
    for (bi, (start, label)) in labels.iter().enumerate() {
        let end = labels.get(bi + 1).map(|(i, _)| *i).unwrap_or(total + 1);
        body.push(Stmt::Scope(ScopeStmt {
            comments: Vec::new(),
            label: label.clone(),
            body: (*start..end).map(inst_stmt).collect(),
            synthetic: true,
        }));
    }
    body
}

fn build_inst(kv: &Kv, inst: &RawInst, by_irseq: &HashMap<i32, String>) -> Instruction {
    let expression = |name: &str| parser::explicit_source_call(name, inst.reads.iter().map(operand_expr).collect());
    let expr = if !inst.instruction {
        Some(expression(&inst.opcode))
    } else {
        match inst.opcode.as_str() {
            "" => None,
            "_return" => Some(ast::leaf("return")),
            "_copy" if inst.reads.len() > 1 => Some(ast::call(
                ast::MEMBER_READ_OP,
                inst.reads.iter().map(operand_expr).collect(),
            )),
            "_copy" => inst.reads.first().map(operand_expr),
            "_goto" => Some(ast::call(
                "_goto",
                inst.reads.iter().map(|o| label_leaf(o, by_irseq)).collect(),
            )),
            "_branch" => {
                let mut args = Vec::with_capacity(inst.reads.len());
                for (i, o) in inst.reads.iter().enumerate() {
                    args.push(if i == 0 {
                        operand_expr(o)
                    } else {
                        label_leaf(o, by_irseq)
                    });
                }
                Some(ast::call("_branch", args))
            }
            op => Some(expression(op)),
        }
    };
    let write_types = if inst.write_types.iter().all(String::is_empty) {
        Vec::new()
    } else {
        inst.write_types.clone()
    };
    let binding = if inst.writes.is_empty() {
        ast::WriteBinding::Implicit
    } else if inst.opcode == "xvalue/_setlangtype" || matches!(store_callee(kv, &inst.opcode),
        Some(StoreCallee::Rwfunc(signature) | StoreCallee::DefRwkernel(signature)) if signature.readable_output().is_some())
    {
        ast::WriteBinding::Arrow
    } else {
        ast::WriteBinding::Assignment
    };
    Instruction { binding, expr, writes: inst.writes.clone(), write_types, ..Instruction::default() }
}

pub fn check_sub_arity(op: &str, reads: usize, writes: usize) -> Result<(), String> {
    if op == "sub" && (reads != 2 || writes != 1) {
        return Err(format!(
            "sub must emit 2 reads / 1 write (got {reads}/{writes})"
        ));
    }
    Ok(())
}

fn creation_time(kv: &Kv, key: &str) -> Result<Option<i64>, String> {
    let current = kv.get_one(key);
    if current.is_empty() { return Ok(None); }
    if ffi::wire_langtype(&current).as_deref() != Some("int64") {
        return Err(format!("{key}: invalid ctime"));
    }
    let bytes = ffi::xh_body_slice(&current).try_into().map_err(|_| format!("{key}: invalid ctime"))?;
    Ok(Some(i64::from_le_bytes(bytes)))
}

pub fn next_ctime(kv: &Kv, key: &str) -> Result<i64, String> {
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_err(|error| error.to_string())?;
    let now = i64::try_from(now.as_nanos()).map_err(|error| error.to_string())?;
    let next = creation_time(kv, key)?.unwrap_or(0)
        .checked_add(1)
        .ok_or_else(|| format!("{key}: ctime overflow"))?;
    Ok(next.max(now))
}

pub(crate) enum Cell<'a> {
    Call(bool, &'a str, i32, i32, u8, Pos),
    Slot(&'a str, &'a str, u8),
    Characters(&'a str, &'a str, &'a str),
    Literal(&'a str, &'a [u8]),
}

fn may_loop(body: &[Stmt]) -> bool {
    body.iter().any(|statement| match statement {
        Stmt::While(_) | Stmt::For(_) | Stmt::Scope(_) => true,
        Stmt::If(branch) => may_loop(&branch.then_) || may_loop(&branch.else_),
        _ => false,
    })
}

pub(crate) fn visit_source(
    library: &Kv,
    name: &str,
    source: &str,
    emit: impl FnMut(u32, i32, Cell) -> Result<(), String>,
) -> Result<bool, String> {
    visit_checked(checked_source(library, name, source, None)?, emit)
}

pub(crate) fn visit_function(
    library: &Kv,
    name: &str,
    emit: impl FnMut(u32, i32, Cell) -> Result<(), String>,
) -> Result<bool, String> {
    visit_checked(stored_function(library, name)?, emit)
}

struct CheckedFunction {
    declaration: Func,
    source: Func,
    analyzed: AnalyzedFunc,
    structures: lower::StructTable,
}

pub fn checked_function(library: &Kv, name: &str) -> Result<Func, String> {
    let mut checked = stored_function(library, name)?;
    checked.source.sig = checked.analyzed.func.sig;
    Ok(checked.source)
}

pub(crate) fn checked_declaration(library: &Kv, name: &str) -> Result<Func, String> {
    Ok(stored_function(library, name)?.declaration)
}

fn stored_function(library: &Kv, name: &str) -> Result<CheckedFunction, String> {
    let base = keytree::lib_symbol(name);
    let wire = library.get_one(&keytree::lib_source(&base));
    if ffi::wire_langtype(&wire).as_deref() != Some("[]char/utf8")
        || !matches_cell(&library.get_one(&format!("{base}/")), kvkind::KIND_RWFUNC, &[])
    {
        return Err(format!("{name}: missing rwfunc source"));
    }
    let source = std::str::from_utf8(ffi::xh_body_slice(&wire))
        .map_err(|_| format!("{name}: invalid UTF-8 source"))?;
    checked_source(library, name, source, Some(&base))
}

fn checked_source(
    library: &Kv,
    name: &str,
    source: &str,
    expected: Option<&str>,
) -> Result<CheckedFunction, String> {
    let (file, diagnostics) = parser::parse_in_library(source, Some(library))?;
    if let Some(error) = diagnostics.iter().find(|item| !item.info && !item.warn) {
        return Err(error.string());
    }
    let [function] = file.funcs.as_slice() else {
        return Err("expected one rwfunc declaration".into());
    };
    let signature = &function.sig;
    if !function.pkg.is_empty() || function.declaration.is_none()
        || !file.structs.is_empty() || !file.types.is_empty()
        || !file.init_body.is_empty() || !file.top_level_calls.is_empty()
    {
        return Err(format!("expected only rwfunc {name}"));
    }
    let package = match name.strip_suffix(&signature.name) {
        Some("") => Some(""),
        Some(prefix) => prefix.strip_suffix('/'),
        None => None,
    }.ok_or_else(|| format!("expected only rwfunc {name}"))?;
    if !matches_target(library, &keytree::lib_symbol(name), &function.architecture) {
        return Err(format!("{name}: .src does not match .target"));
    }
    let unit = UnitNames::from([(name.to_owned(), Definition::Rwfunc(0))]);
    let mut signatures = HashMap::from([(name.to_string(), signature.clone())]);
    let mut external = Externals { store: Some(library), cache: HashMap::new(), structures: HashMap::new(), parents: HashMap::new() };
    let mut normalized = function.clone();
    external.resolve_function(&mut normalized, &unit)?;
    external.add_signatures(&mut signatures);
    let structures = std::mem::take(&mut external.structures);
    normalized.pkg = package.to_string();
    let mut analyzed = analyze_functions(&file, std::slice::from_ref(&normalized), &unit, &structures, &mut signatures, &mut external)?;
    if let Some(base) = expected {
        if !matching_tables(library, base, &analyzed[0], &structures)? {
            return Err(format!("{name}: .src does not match .param or .text"));
        }
    }
    let mut declaration = file.funcs.into_iter().next().unwrap();
    declaration.pkg = package.to_owned();
    Ok(CheckedFunction { declaration, source: normalized, analyzed: analyzed.pop().unwrap(), structures })
}

fn visit_checked(
    function: CheckedFunction,
    mut emit: impl FnMut(u32, i32, Cell) -> Result<(), String>,
) -> Result<bool, String> {
    let signature = &function.analyzed.func.sig;
    for (side, parameters) in [(-1, &signature.params), (1, &signature.returns)] {
        for (index, parameter) in parameters.iter().enumerate() {
            let column = side * (index as i32 + 1);
            emit(0, column, Cell::Slot(&parameter.name, &parameter.value_type(), kvkind::parameter_flags(parameter)))?;
        }
    }
    visit_instructions(&function.analyzed, &function.structures, emit)?;
    Ok(may_loop(&function.source.body))
}

fn visit_instructions(
    a: &AnalyzedFunc,
    structs: &lower::StructTable,
    mut emit: impl FnMut(u32, i32, Cell) -> Result<(), String>,
) -> Result<(), String> {
    let fn_ = &a.func;
    let (seq, labels, declared, type_sets, stable) =
        (&a.seq, &a.labels, &a.declared, &a.type_sets, &a.stable);
    let param_coord = &a.slots;

    let source_langtypes = lower::SourceLangtypes::new(&fn_.sig);
    let mut declared_source = source_langtypes.merged_under(declared);
    for (name, kind) in stable {
        if !kind.is_empty() && !kind.contains('|') {
            declared_source
                .entry(name.clone())
                .or_insert_with(|| kind.clone());
        }
    }

    let nr = fn_.sig.num_reads();
    let param_types = fn_.sig.langtype_list();
    let mut param_langtype: HashMap<String, String> = HashMap::new();
    for (i, p) in fn_.sig.params.iter().enumerate() {
        param_langtype.insert(p.name.clone(), param_types[i].clone());
    }
    for (i, r) in fn_.sig.returns.iter().enumerate() {
        param_langtype.insert(r.name.clone(), param_types[nr as usize + i].clone());
    }

    for (i, inst) in seq.iter().enumerate() {
        if let Some((kind, body)) = a.literal_bodies.get(&i) {
            let row = i as u32 + 1;
            let target = param_slot(param_coord, &inst.writes[0]);
            emit(row, 0, Cell::Call(false, "_copy", 1, 1, 0, inst.pos))?;
            emit(row, -1, Cell::Literal(kind, body))?;
            emit(row, 1, Cell::Slot(target, &a.slot_types[i][0], 0))?;
            continue;
        }
        visit_instruction(
            |column, cell| emit(i as u32 + 1, column, cell),
            |column| a.string_literals.get(&(i, column)).map(String::as_str),
            inst,
            &a.slot_types[i],
            labels,
            declared,
            &declared_source,
            type_sets,
            structs,
            param_coord,
            &param_langtype,
            &source_langtypes,
            stable,
        )?;
    }
    #[cfg(feature = "layout-stats")]
    {
        let opcode = keytree::qualified_name(&a.pkg, &fn_.sig.name);
        let (mut concrete, mut union, mut unknown) = (0usize, 0usize, 0usize);
        let mut per_op: std::collections::BTreeMap<
            String,
            (
                std::collections::BTreeSet<String>,
                std::collections::BTreeSet<String>,
            ),
        > = std::collections::BTreeMap::new();
        let mut record = |op: &str, ty: String, write: bool| {
            let members = lower::type_members(&ty);
            if members.is_empty() {
                unknown += 1;
                return;
            }
            if members.len() > 1 {
                union += 1;
            } else {
                concrete += 1;
            }
            let slot = per_op.entry(op.to_string()).or_default();
            let set = if write { &mut slot.1 } else { &mut slot.0 };
            set.insert(ty);
        };
        for (inst, outputs) in seq.iter().zip(&a.slot_types) {
            let (op, reads) = inst.flat();
            if op.is_empty() {
                continue;
            }
            for r in &reads {
                let mut ty = read_slot_type(
                    r,
                    &param_langtype,
                    &source_langtypes,
                    declared,
                    &declared_source,
                    type_sets,
                    structs,
                    stable,
                );
                if ty.is_empty() {
                    ty = lower::literal_slot_type(r);
                }
                record(&op, ty, false);
            }
            for kind in outputs {
                record(&op, kind.clone(), true);
            }
        }
        eprintln!(
            "layout-stats: {opcode}: operands={} concrete={concrete} union={union} unknown={unknown}",
            concrete + union + unknown
        );
        for (op, (reads, writes)) in &per_op {
            let join = |set: &std::collections::BTreeSet<String>| {
                set.iter().cloned().collect::<Vec<_>>().join(";")
            };
            eprintln!(
                "layout-stats-op: {opcode}: {op} reads=[{}] writes=[{}]",
                join(reads),
                join(writes)
            );
        }
    }
    Ok(())
}

fn visit_text(
    function: &AnalyzedFunc,
    structs: &lower::StructTable,
    mut emit: impl FnMut([i32; 2], &str, &[u8]) -> Result<(), String>,
) -> Result<(), String> {
    emit([0, 0], kvkind::KIND_RWFUNC, &kvkind::signature_body(&function.func)?)?;
    visit_instructions(function, structs, |row, column, cell| {
        let key = [i32::try_from(row).map_err(|_| "instruction row exceeds int32")?, column];
        match cell {
            Cell::Call(function, name, reads, writes, flags, _) => {
                let kind = if function { kvkind::KIND_RWFUNC } else { kvkind::KIND_RWKERNEL };
                emit(key, kind, &kvkind::call_body(reads, writes, flags, name)?)
            }
            Cell::Slot(name, kind, _) => emit(key, kvkind::KIND_RWKERNEL, &kvkind::slot_body(name, kind)),
            Cell::Characters(value, kind, ty) => emit(key, ty, &ffi::character_bytes(kind, value)),
            Cell::Literal(kind, bytes) => emit(key, kind, bytes),
        }
    })
}

pub fn matches_cell(wire: &[u8], kind: &str, bytes: &[u8]) -> bool {
    ffi::wire_langtype(wire).as_deref() == Some(kind) && ffi::xh_body_slice(wire) == bytes
}

fn matches_target(kv: &Kv, base: &str, architecture: &str) -> bool {
    let target = kv.get_one(&keytree::lib_target(base));
    match architecture {
        ast::DEFAULT_ARCHITECTURE => target.is_empty(),
        _ => matches_cell(&target, "[]char/utf8", architecture.as_bytes()),
    }
}

fn unchanged_function(
    kv: &Kv,
    base: &str,
    function: &AnalyzedFunc,
    structs: &lower::StructTable,
    source: &str,
) -> Result<bool, String> {
    if !matches_target(kv, base, &function.func.architecture)
        || !matches_cell(&kv.get_one(&keytree::lib_source(base)), "[]char/utf8", source.as_bytes())
        || !matches_cell(&kv.get_one(&format!("{base}/")), kvkind::KIND_RWFUNC, &[])
        || creation_time(kv, &format!("{base}/‥ctime"))?.is_none()
        || !matching_tables(kv, base, function, structs)?
    {
        return Ok(false);
    }
    let signature = &function.func.sig;
    let labels = keytree::lib_labels_dir(&function.pkg, &signature.name);
    if kv.list(&labels, false, false).len() != function.labels.len() { return Ok(false); }
    for (label, row) in &function.labels {
        let key = keytree::lib_label(&function.pkg, &signature.name, label);
        if !matches_cell(&kv.get_one(&key), "int64", &(*row as i64).to_le_bytes()) { return Ok(false); }
    }
    let key = format!("{base}/{}{}", keytree::RUNTIME_MEMBER_SEP, keytree::SEG_CRASH_RESUME);
    let record = kv.get_one(&key);
    Ok(match &function.crash_resume {
        Some(value) => {
            let (text, kind) = crash_resume_record(value);
            matches_cell(&record, &kind, text.as_bytes())
        }
        None => record.is_empty(),
    })
}

fn matching_tables(kv: &Kv, base: &str, function: &AnalyzedFunc, structs: &lower::StructTable) -> Result<bool, String> {
    let signature = &function.func.sig;
    let keys = kv.list(&format!("{base}/"), false, false);
    for (directory, params) in [(keytree::lib_parameter_dir(base), true), (keytree::lib_text_dir(base), false)] {
        if !keys.iter().any(|key| key == &directory[base.len() + 1..]) { return Ok(false); }
        let table = kv.coordinates(&directory)?;
        let mut same = true;
        let mut count = 0;
        let compare = |coordinate @ [row, column]: [i32; 2], kind: &str, bytes: &[u8]| {
            count += 1;
            let wire = table.read(row, column);
            same &= matches_cell(&wire, kind, bytes) && (params || ffi::local_type_plan(&wire) ==
                function.local_types.get(&coordinate).map(Vec::as_slice));
            Ok(())
        };
        if params { visit_parameters(signature, compare)? } else { visit_text(function, structs, compare)? }
        if !same || count != kv.list(&directory, false, false).len() { return Ok(false); }
    }
    Ok(true)
}

fn invalidate_compiled_function(kv: &mut Kv, name: &str) -> Result<(), String> {
    let generated = keytree::lib_symbol(&symbol::rwkernel_instruction_prefixed_name(name));
    let existing = kv.get_one(&generated);
    if ffi::wire_langtype(&existing).as_deref() == Some(kvkind::KIND_DEF_RWKERNEL)
        && kvkind::body(&existing).get(5..) == Some(name.as_bytes())
    {
        kv.del(&generated)?;
        kv.del_tree(&keytree::lib_parameter_dir(&generated))?;
        kv.del(&format!("{generated}/.isa"))?;
        for group in BINARY_GROUPS {
            let directory = format!("{generated}/{group}/");
            if !kv.langtype_of(&directory).is_empty() { continue; }
            for binary in kv.list(&directory, false, true).into_iter().filter(|name| binary_leaf(name)) {
                kv.del(&format!("{directory}{binary}"))?;
            }
            if kv.list(&directory, false, true).is_empty() { kv.del(&directory)?; }
        }
    }
    Ok(())
}

fn write_func(
    kv: &mut Kv,
    a: &AnalyzedFunc,
    structs: &lower::StructTable,
    source: Option<&str>,
) -> Result<(), String> {
    let pkg = a.pkg.as_str();
    let fn_ = &a.func;
    let name = keytree::qualified_name(pkg, &fn_.sig.name);
    let func_dir = keytree::lib_symbol(&name);
    if let Some(source) = source {
        if unchanged_function(kv, &func_dir, a, structs, source)? { return Ok(()); }
    }
    invalidate_compiled_function(kv, &name)?;
    let ctime_key = format!("{func_dir}/‥ctime");
    let ctime = next_ctime(kv, &ctime_key)?;

    let werr = |e: String| format!("kvspace write {func_dir}: {e}");
    let directory = format!("{func_dir}/");
    kv.del_tree(&directory).map_err(werr)?;
    write_parameters(kv, &func_dir, &fn_.sig)?;

    kvkind::new_rwfunc_dir(kv, &directory).map_err(werr)?;
    if fn_.architecture != ast::DEFAULT_ARCHITECTURE {
        ffi::new_char_byte(kv, &keytree::lib_target(&func_dir), fn_.architecture.as_bytes(), "[]char/utf8")
            .map_err(werr)?;
    }
    let text_dir = keytree::lib_text_dir(&func_dir);
    kv.mkindex(&text_dir).map_err(werr)?;
    if let Some(source) = source {
        ffi::new_char_byte(kv, &keytree::lib_source(&func_dir), source.as_bytes(), "[]char/utf8")
            .map_err(werr)?;
    }
    let table = kv.coordinates(&text_dir)?;
    visit_text(a, structs, |key, kind, bytes| {
        table.write(key, kind, bytes, a.local_types.get(&key).map(Vec::as_slice))
    }).map_err(werr)?;
    let labels = &a.labels;
    if !labels.is_empty() {
        kv.mkindex(&keytree::lib_labels_dir(pkg, &fn_.sig.name))
            .map_err(werr)?;
        for (label, irseq) in labels {
            ffi::new_int64(
                kv,
                &keytree::lib_label(pkg, &fn_.sig.name, label),
                *irseq as i64,
                "int64",
            )
            .map_err(werr)?;
        }
    }
    if let Some(resumability) = &a.crash_resume {
        let (text, langtype) = crash_resume_record(resumability);
        let key = format!(
            "{func_dir}/{}{}",
            keytree::RUNTIME_MEMBER_SEP,
            keytree::SEG_CRASH_RESUME
        );
        ffi::new_char_byte(kv, &key, text.as_bytes(), &langtype).map_err(werr)?;
    }
    ffi::new_int64(kv, &ctime_key, ctime, "int64").map_err(werr)?;
    Ok(())
}

fn crash_resume_record(resumability: &crash_resume::Resumability) -> (String, String) {
    (resumability.to_string(), "[]char/utf8".to_string())
}

pub fn write_struct_decl(kv: &mut Kv, decl: &StructDecl) -> Result<(), String> {
    let base = keytree::lib_func(&decl.pkg, &decl.name);
    let werr = |e: String| format!("kvspace write {base}: {e}");
    kv.del_tree(&base).map_err(werr)?;
    kvkind::new_struct(kv, &base).map_err(werr)?;
    for field in &decl.fields {
        let key = format!("{base}{}", field.name);
        if field.ty.starts_with("/lib/") {
            kv.copy_tree(&field.ty, &key).map_err(werr)?;
        }
        ffi::xvalue_to_wire(kv, &key, &field.ty, &field.body).map_err(werr)?;
    }
    Ok(())
}

pub fn write_rwkernel_decl(kv: &mut Kv, signature: &FuncSig) -> Result<(), String> {
    declare_rwkernel(kv, signature, false)
}

pub fn declare_rwkernel(kv: &mut Kv, signature: &FuncSig, registering: bool) -> Result<(), String> {
    if unchanged_declaration(kv, signature, registering)? { return Ok(()); }
    let base = keytree::lib_symbol(&signature.name);
    if !kv.get_one(&base).is_empty() {
        kv.del_tree(&keytree::lib_parameter_dir(&base))?;
    }
    write_parameters(kv, &base, signature)?;
    kvkind::new_def_rwkernel(kv, &base, signature.num_reads(), signature.num_writes(), signature.dynamic(), "")
}

pub fn unchanged_declaration(kv: &Kv, signature: &FuncSig, registering: bool) -> Result<bool, String> {
    signature.check_bit_writes()?;
    let opcode = signature.name.as_str();
    if !symbol::rwkernel_instruction_has_prefix(opcode) || symbol::rwkernel_instruction_basename(opcode) == "_" {
        return Err(format!("{opcode}: 读写码名称末段必须以 _ 开头且不能仅为 _"));
    }
    let base = keytree::lib_symbol(opcode);
    let nr = signature.num_reads();
    let nw = signature.num_writes();
    let existing = kv.get_one(&base);
    if !existing.is_empty() {
        if kvkind::body(&existing).len() > 5 {
            return Err(format!("{base}: conflicts with compiled {}", String::from_utf8_lossy(&kvkind::body(&existing)[5..])));
        }
        if registering || !kv.list(&format!("{base}/.implementation/"), false, true).is_empty() {
            if ffi::wire_langtype(&existing).as_deref() != Some(kvkind::KIND_DEF_RWKERNEL)
                || kvkind::counts(&existing) != (nr, nw, signature.dynamic())
            {
                return Err(format!("{base}: conflicting rwkernel declaration"));
            }
            let current = reconstruct_sig(kv, &base, opcode, nr, nw, signature.dynamic());
            if !same_parameters(&current, signature) {
                return Err(format!("{base}: conflicting rwkernel declaration"));
            }
            return Ok(true);
        }
    }
    Ok(false)
}

pub fn publish_definition(kv: &mut Kv, name: &str, source: &str) -> Result<(), String> {
    let entry = symbol::rwkernel_instruction_prefixed_name(source);
    if name != entry {
        return Err(format!("{source}: whole function entry must be {entry}, got {name}"));
    }
    let base = keytree::lib_symbol(name);
    check_library_names(Some(kv), [(base.clone(), kvkind::KIND_DEF_RWKERNEL)])?;
    let existing = kv.get_one(&base);
    if !existing.is_empty() && kvkind::body(&existing).get(5..) != Some(source.as_bytes()) {
        return Err(format!("{base}: cannot publish {source} over an independent definition"));
    }
    let Some(StoreCallee::Rwfunc(mut signature)) = store_callee(kv, source) else {
        return Err(format!("{source}: missing function"));
    };
    for parameter in signature.params.iter_mut().chain(&mut signature.returns) {
        if parameter.fixed_path().is_none() {
            parameter.by_ref.remove(0);
        }
    }
    if !existing.is_empty() { kv.del_tree(&keytree::lib_parameter_dir(&base))?; }
    write_parameters(kv, &base, &signature)?;
    kvkind::new_def_rwkernel(kv, &base, signature.num_reads(), signature.num_writes(), signature.dynamic(), source)?;
    Ok(())
}

fn collect_insts(
    body: Vec<Stmt>,
    seq: &mut Vec<Instruction>,
    labels: &mut HashMap<String, i32>,
) -> Result<(), String> {
    for st in body {
        match st {
            Stmt::Instruction(s) => seq.push(s),
            Stmt::Scope(s) => {
                if s.label.is_empty() {
                    return Err("block with empty label".to_string());
                }
                if labels.contains_key(&s.label) {
                    return Err(format!(
                        "duplicate block label {:?} (labels must be unique per function; `_<name>_<n>` names are reserved for lowered control flow)",
                        s.label
                    ));
                }
                let start = seq.len() as i32 + 1;
                if seq.last().is_some_and(|last| !inst_is_terminator(last)) {
                    return Err(format!(
                        "control falls through into block label {:?} (previous instruction is not return/goto/branch)",
                        s.label
                    ));
                }
                labels.insert(s.label.clone(), start);
                collect_insts(s.body, seq, labels)?;
                let terminated =
                    (seq.len() as i32) >= start && seq.last().is_some_and(inst_is_terminator);
                if s.synthetic && !terminated {
                    return Err(format!(
                        "synthetic block {:?} does not end with return/goto/br",
                        s.label
                    ));
                }
            }
            _ => {
                return Err(format!(
                    "unexpected statement after lowering: {}",
                    st.first_line()
                ))
            }
        }
    }
    Ok(())
}

fn jump_columns(operation: &str, count: usize) -> Result<&'static [usize], String> {
    match operation {
        "goto" if count == 1 => Ok(&[0]),
        "branch" if count == 3 => Ok(&[1, 2]),
        "goto" | "branch" => Err(format!("{operation} expects {} read(s), got {count}", if operation == "goto" { 1 } else { 3 })),
        _ => Ok(&[]),
    }
}

fn langtype_error(instruction: &Instruction, message: impl std::fmt::Display) -> String {
    format!("{}:{}: xvalue/_setlangtype: {message}", instruction.pos.line, instruction.pos.col)
}

fn rename_local(expression: &mut Expr, name: &str, alias: &str) {
    if expression.is_leaf() && expression.quote == 0 && expression.val == name {
        alias.clone_into(&mut expression.val);
    }
    let operands = match expression.op.as_str() {
        "branch" | ast::MEMBER_READ_OP => &mut expression.args[..1],
        "goto" => return,
        _ => &mut expression.args[..],
    };
    for argument in operands { rename_local(argument, name, alias); }
}

type LocalTypes = HashMap<[i32; 2], Vec<u8>>;

fn concrete_local(declared: &str, expression: &Expr) -> String {
    let Some(element) = declared.strip_prefix("[]").or_else(|| declared.strip_prefix("[+]")) else {
        return declared.to_owned();
    };
    if expression.is_array_literal() || expression.op == "ndarray/fill" {
        return format!("[{}]{element}", expression.args.len());
    }
    if expression.lit == ast::LitKind::LitString {
        let length = if element == "char/utf32" { expression.val.chars().count() } else { expression.val.len() };
        return format!("[{length}]{element}");
    }
    declared.to_owned()
}

fn specialize_local(
    name: &str, sequence: &mut [Instruction], rows: &[usize], successors: &[[Option<usize>; 2]],
    signatures: &lower::SigTable, external: &Externals, coordinates: &mut HashMap<String, String>, types: &mut LocalTypes,
) -> Result<(), String> {
    #[derive(Clone, Copy, Default)]
    struct Local { kind: usize, addressed: bool, change: Option<usize> }
    let mut entries: Vec<Option<Local>> = vec![None; rows.len()];
    let mut pending = vec![(0, Local::default())];
    let mut kinds = vec![String::new()];
    let mut versions = vec![0; rows.len()];
    while let Some((index, mut local)) = pending.pop() {
        let row = rows[index];
        let instruction = &sequence[row];
        let error = |message: String| langtype_error(instruction, format!("{name}: {message}"));
        if let Some(earlier) = entries[index] {
            if earlier.kind != local.kind {
                let origin = local.change.or(earlier.change).unwrap_or(row);
                return Err(langtype_error(&sequence[origin], format!(
                    "{name}: 控制流汇合或回边类型不一致，{:?} 和 {:?}", kinds[earlier.kind], kinds[local.kind]
                )));
            }
            if earlier.addressed || !local.addressed { continue; }
        }
        entries[index] = Some(local);
        let (operation, reads) = instruction.flat();
        let operands = match operation.as_str() {
            "branch" => &reads[..1], "goto" => &reads[..0], _ => &reads[..],
        };
        let reading = operands.iter().any(|value| value == name);
        let writing = instruction.writes.iter().position(|value| value == name);
        if reading && local.kind == 0 { return Err(error("读取前未初始化".into())); }
        if reading && operation == ast::ABSOLUTE_STACK_KEY_OP { local.addressed = true; }
        if let Some(column) = writing {
            let declared = instruction.write_types.get(column).map_or("", String::as_str);
            let current = &kinds[local.kind];
            let target = if instruction.changes_langtype() {
                if local.kind == 0 { return Err(error("必须先初始化局部键".into())); }
                if local.addressed { return Err(error("已取址，不能改变类型".into())); }
                local.change = Some(row);
                let target = super::langtype::reinterpret_target(current, declared);
                if !super::langtype::can_reinterpret(current, &target, |key| external.parent(key), None) {
                    return Err(error(format!("{current} 与 {declared} 的编码位宽、存储布局或形状不一致")));
                }
                target
            } else if local.kind == 0 {
                let expression = instruction.expr.as_ref().unwrap();
                let needs_value = lower::sig_lookup(signatures, expression)
                    .and_then(|signature| signature.returns.get(column)).and_then(|parameter| parameter.effect)
                    .is_some_and(|effect| !effect.initializes());
                if needs_value || crash_resume::op_spec(&operation).is_some_and(|effect| effect.write == crash_resume::WriteMode::Partial) {
                    return Err(error("原地或部分写入不能初始化局部键".into()));
                }
                if declared.is_empty() { return Err(error("初始化需声明具体类型".into())); }
                let target = concrete_local(declared, expression);
                if target.starts_with('[') && !lower::is_fixed_width_array(&target) {
                    return Err(error("改型前需确定数组形状".into()));
                }
                target
            } else {
                if !declared.is_empty() && !lower::value_matches(declared, current) {
                    return Err(error(format!("已声明为 {current}，不能直接改为 {declared}")));
                }
                current.clone()
            };
            local.kind = kinds.iter().position(|kind| *kind == target).unwrap_or_else(|| {
                kinds.push(target);
                kinds.len() - 1
            });
        }
        if reading || writing.is_some() { versions[index] = local.kind; }
        for &next in successors[row].iter().flatten() {
            let target = rows.partition_point(|&row| row < next);
            if target < rows.len() { pending.push((target, local)); }
        }
    }
    let longest = kinds.iter().map(|kind| kind.len()).max().unwrap_or(0);
    let capacity = u16::try_from(longest).map_err(|_| format!("{name}: langtype 超长"))?;
    for ((&row, entry), version) in rows.iter().zip(entries).zip(versions) {
        let instruction = &mut sequence[row];
        if let Some(column) = instruction.writes.iter().position(|output| output == name) {
            let Some(entry) = entry else {
                return Err(langtype_error(instruction, format!("无法证明不可达位置 {name} 的类型")));
            };
            if instruction.changes_langtype() || entry.kind == 0 {
                let mut metadata = capacity.to_le_bytes().to_vec();
                metadata.extend_from_slice(kinds[entry.kind].as_bytes());
                types.insert([row as i32 + 1, column as i32 + 1], metadata);
            }
            instruction.write_types.resize(instruction.writes.len(), String::new());
            instruction.write_types[column].clone_from(&kinds[version]);
        }
        if version <= 1 { continue; }
        let alias = format!("{name}<{version}>");
        coordinates.entry(alias.clone()).or_insert_with(|| name.to_owned());
        if let Some(expression) = &mut instruction.expr { rename_local(expression, name, &alias); }
        for output in &mut instruction.writes {
            if output == name { output.clone_from(&alias); }
        }
    }
    Ok(())
}

fn specialize_local_types(
    sequence: &mut [Instruction], successors: &[[Option<usize>; 2]], ordinary: bool,
    signatures: &lower::SigTable, external: &Externals, coordinates: &mut HashMap<String, String>,
) -> Result<LocalTypes, String> {
    let mut types = LocalTypes::new();
    let mut accesses = std::collections::BTreeMap::new();
    for instruction in sequence.iter().filter(|step| step.changes_langtype()) {
        let invalid = || langtype_error(instruction, "只允许 xvalue/_setlangtype() -> (局部键:具体类型)");
        let ([name], [target]) = (&instruction.writes[..], &instruction.write_types[..]) else { return Err(invalid()) };
        if !ordinary || !lower::slot_is_plain_name(name)
            || name == "_" || name.ends_with('/') || coordinates.contains_key(name) || target.is_empty()
        {
            return Err(invalid());
        }
        accesses.entry(name.clone()).or_insert_with(Vec::new);
    }
    if accesses.is_empty() { return Ok(types); }
    let mut control = Vec::new();
    for (row, instruction) in sequence.iter().enumerate() {
        let (_, reads) = instruction.flat();
        if inst_is_terminator(instruction) { control.push(row); }
        for key in reads.iter().chain(&instruction.writes) {
            if let Some(rows) = accesses.get_mut(key) { rows.push(row); }
        }
    }
    for (name, mut rows) in accesses {
        rows.extend_from_slice(&control);
        rows.sort_unstable();
        rows.dedup();
        specialize_local(&name, sequence, &rows, successors, signatures, external, coordinates, &mut types)?;
    }
    Ok(types)
}

fn to_wire(ty: &str) -> String {
    ty.trim_end_matches("...")
        .trim_start_matches(['*', '@'])
        .to_string()
}

fn slot_static_type(
    name: &str,
    param_langtype: &HashMap<String, String>,
    source_langtypes: &lower::SourceLangtypes,
    declared: &HashMap<String, String>,
    declared_source: &HashMap<String, String>,
    type_sets: &HashMap<String, Vec<String>>,
    structs: &lower::StructTable,
    stable: &HashMap<String, String>,
) -> String {
    let (lookup_name_owned, is_deref) = lower::normalize_slot_name(name);
    let lookup_name = lookup_name_owned.as_str();
    if let Some(t) = param_langtype.get(lookup_name) {
        return narrow_union(t.clone(), lookup_name, stable);
    }
    if !lower::slot_is_plain_name(name) {
        let resolved = lower::resolve_slot_type(name, declared_source, structs, declared_source)
            .or_else(|| lower::resolve_slot_type(name, declared, structs, declared));
        if let Some(resolved) = resolved {
            let wire = to_wire(&resolved);
            if !wire.is_empty() {
                return narrow_union(wire, name, stable);
            }
        }
    }
    let declared_any = declared.get(lookup_name).filter(|t| !t.is_empty());
    if let Some(t) = declared_any {
        let value = if is_deref {
            lower::deref_value_type(t)
        } else {
            t.as_str()
        };
        if !value.is_empty() {
            return narrow_union(value.to_string(), lookup_name, stable);
        }
    }
    if let Some(t) = source_langtypes.langtype_wire(lookup_name) {
        if !t.is_empty() {
            return narrow_union(t, lookup_name, stable);
        }
    }
    let inferred = stable.get(lookup_name).filter(|t| !t.is_empty()).cloned()
        .or_else(|| lower::type_set_slot_type(type_sets, lookup_name))
        .unwrap_or_default();
    if is_deref { lower::deref_value_type(&inferred).to_string() } else { inferred }
}

fn read_slot_type(
    name: &str,
    param_langtype: &HashMap<String, String>,
    source_langtypes: &lower::SourceLangtypes,
    declared: &HashMap<String, String>,
    declared_source: &HashMap<String, String>,
    type_sets: &HashMap<String, Vec<String>>,
    structs: &lower::StructTable,
    stable: &HashMap<String, String>,
) -> String {
    slot_static_type(
        name,
        param_langtype,
        source_langtypes,
        declared,
        declared_source,
        type_sets,
        structs,
        stable,
    )
}

fn annotate_slot_types(
    seq: &mut [Instruction],
    declared: &HashMap<String, String>,
    type_sets: &HashMap<String, Vec<String>>,
    stable: &mut HashMap<String, String>,
    sigs: &lower::SigTable,
    structs: &lower::StructTable,
    coord: &HashMap<String, String>,
) {
    for inst in seq.iter_mut() {
        if inst.writes.is_empty() {
            continue;
        }
        let Some(expr) = inst.expr.as_ref() else {
            continue;
        };
        let ty = if expr.is_leaf() {
            let resolved = lower::resolve_slot_type(&expr.val, declared, structs, declared)
                .or_else(|| lower::resolve_slot_type(&expr.val, stable, structs, stable));
            resolved.unwrap_or_default()
        } else {
            expr_slot_type(expr, declared, sigs, stable, structs, coord).unwrap_or_default()
        };
        if !inst.expr.as_ref().is_some_and(|e| e.op == "ndarray/set") {
            let ty = (!ty.is_empty()).then_some(ty);
            if let Some(ty) = ty.filter(|value| !value.is_empty()) {
                if inst.write_types.len() < inst.writes.len() {
                    inst.write_types.resize(inst.writes.len(), String::new());
                }
                if inst.write_types[0].is_empty() {
                    inst.write_types[0] = ty;
                }
            }
        }
        let learned: Vec<(String, String)> = inst
            .writes
            .iter()
            .zip(&inst.write_types)
            .filter(|(_, write_type)| !write_type.is_empty() && !write_type.contains('|'))
            .filter(|(write, _)| {
                !declared.contains_key(*write)
                    && !type_sets
                        .get(*write)
                        .is_some_and(|members| members.len() > 1)
                    && !stable.contains_key(*write)
            })
            .map(|(write, write_type)| (write.clone(), write_type.clone()))
            .collect();
        for (write, write_type) in learned {
            stable.entry(write).or_insert(write_type);
        }
    }
}

fn expr_slot_type(
    expr: &ast::Expr,
    declared: &HashMap<String, String>,
    sigs: &lower::SigTable,
    derived: &HashMap<String, String>,
    structs: &lower::StructTable,
    coord: &HashMap<String, String>,
) -> Option<String> {
    if expr.op == ast::DEREF_OP || expr.op == ast::MEMBER_READ_OP {
        return value_type_of(expr, declared, derived, structs, coord);
    }
    if lower::is_cast_op(&expr.op) || expr.op.starts_with("char/") {
        return Some(expr.op.clone());
    }
    let Some(sig) = lower::sig_lookup(sigs, expr) else {
        let argument_types: Vec<Option<String>> = expr
            .args
            .iter()
            .map(|argument| value_type_of(argument, declared, derived, structs, coord))
            .collect();
        let argument_literals: Vec<Option<String>> = expr
            .args
            .iter()
            .map(|argument| {
                (argument.is_leaf() && argument.quote != 0 && !argument.val.is_empty())
                    .then(|| argument.val.clone())
            })
            .collect();
        return lower::call_result_type(&expr.op, &argument_types, &argument_literals);
    };
    let first = sig.returns.first()?;
    if matches!(first.ty.as_str(), "" | "struct" | "[]bit") || first.ty.contains('|') {
        return None;
    }
    Some(first.ty.clone())
}

fn value_type_of(
    expr: &ast::Expr,
    declared: &HashMap<String, String>,
    derived: &HashMap<String, String>,
    structs: &lower::StructTable,
    coord: &HashMap<String, String>,
) -> Option<String> {
    if expr.op == ast::DEREF_OP {
        let inner = expr.args.first()?;
        let (name, _) = lower::normalize_slot_name(&inner.val);
        let ty = value_type_of(
            &ast::Expr {
                val: name,
                ..inner.clone()
            },
            declared,
            derived,
            structs,
            coord,
        )?;
        return Some(lower::deref_value_type(&ty).to_string());
    }
    if expr.op == ast::MEMBER_READ_OP {
        let base = expr.args.first()?;
        let base_type = value_type_of(base, declared, derived, structs, coord)?;
        let tail: Vec<&str> = expr.args.iter().skip(1).map(|a| a.val.as_str()).collect();
        let member = tail.join("/");
        return lower::member_chain_type(&base_type, &member, structs)
            .or_else(|| {
                tail.iter()
                    .all(|segment| segment.starts_with('[') && segment.ends_with(']'))
                    .then(|| lower::container_value(&base_type))
                    .flatten()
            });
    }
    if expr.val.is_empty() {
        return None;
    }
    if let Some(name) = coord
        .iter()
        .find(|(_, coordinate)| coordinate.as_str() == expr.val)
        .map(|(name, _)| name.clone())
    {
        return declared
            .get(&name)
            .cloned()
            .or_else(|| derived.get(&name).cloned());
    }
    declared
        .get(&expr.val)
        .or_else(|| derived.get(&expr.val))
        .cloned()
}

fn member_read_type(
    s: &Instruction,
    declared: &HashMap<String, String>,
    structs: &lower::StructTable,
    stable: &HashMap<String, String>,
) -> Option<String> {
    let e = s.expr.as_ref()?;
    if e.is_leaf() || e.op != ast::MEMBER_READ_OP {
        return None;
    }
    let base = e.args.first()?;
    let (base_name, _) = lower::normalize_slot_name(&base.val);
    let base_type = declared
        .get(&base.val)
        .or_else(|| declared.get(&base_name))
        .or_else(|| stable.get(&base.val))
        .or_else(|| stable.get(&base_name))?;
    let tail: Vec<_> = e.args.iter().skip(1).map(|field| field.val.as_str()).collect();
    lower::member_chain_type(base_type.trim_start_matches('*'), &tail.join("/"), structs)
}

fn write_slot_type(
    s: &Instruction,
    j: usize,
    orig: &str,
    param_langtype: &HashMap<String, String>,
    source_langtypes: &lower::SourceLangtypes,
    declared: &HashMap<String, String>,
    declared_source: &HashMap<String, String>,
    type_sets: &HashMap<String, Vec<String>>,
    structs: &lower::StructTable,
    stable: &HashMap<String, String>,
) -> String {
    let (name, _) = lower::normalize_slot_name(orig);
    if let Some(t) = param_langtype.get(&name) {
        return t.clone();
    }
    if let Some(t) = s.write_types.get(j).filter(|t| !t.is_empty()) {
        return t.clone();
    }

    if s.expr.as_ref().is_some_and(|e| e.op == "ndarray/set") {
        if let Some(t) = lower::resolve_slot_type(orig, declared_source, structs, declared_source)
            .or_else(|| lower::resolve_slot_type(orig, declared, structs, declared))
        {
            if !t.is_empty() {
                return t;
            }
        }
    }
    if let Some(t) = member_read_type(s, declared, structs, stable) {
        return t;
    }
    if let Some(t) = lower::resolve_slot_type(orig, declared_source, structs, declared_source) {
        return narrow_union(t, orig, stable);
    }
    slot_static_type(
        orig,
        param_langtype,
        source_langtypes,
        declared,
        declared_source,
        type_sets,
        structs,
        stable,
    )
}

fn narrow_union(ty: String, name: &str, stable: &HashMap<String, String>) -> String {
    if !ty.contains('|') {
        return ty;
    }
    match stable.get(name).filter(|k| !k.contains('|')) {
        Some(k) if lower::type_members(&ty).contains(&k.as_str()) => k.clone(),
        _ => ty,
    }
}


#[allow(clippy::too_many_arguments)]
fn param_slot<'a>(params: &'a HashMap<String, String>, text: &'a str) -> &'a str {
    if let Some(value) = params.get(text) {
        return value.as_str();
    }
    let (bare, dereferenced) = lower::normalize_slot_name(text);
    if dereferenced {
        if let Some(value) = params.get(&bare) {
            return value.as_str();
        }
    }
    text
}

fn typed_literal(
    instruction: &Instruction, outputs: &[String], external: &Externals,
) -> Result<Option<(String, Vec<u8>)>, String> {
    let ([target], Some(expression)) = (outputs, instruction.expr.as_ref()) else { return Ok(None) };
    if instruction.writes[0] == "_" { return Ok(None); }
    let literal = match &expression.args[..] {
        [argument] if expression.call_kind == ast::CallKind::Rwkernel && expression.call_name() == "_copy" => argument,
        _ => expression,
    };
    let accepts_literal = |kind: &str| kind == "bool" || builtin::is_int_kind(kind)
        || builtin::float_format(kind).is_some() || super::langtype::named_element(kind).is_some();
    let mut kind = target.clone();
    if literal.is_array_literal() {
        let Some((shape, element)) = target.split_once(']') else { return Ok(None) };
        if matches!(element, "int64" | "float64") || !accepts_literal(element) {
            return Ok(None);
        }
        if matches!(shape, "[" | "[+") {
            kind = format!("[{}]{element}", literal.args.len());
        }
        if literal.op == "[]" && literal.args.is_empty() && kind.starts_with("[0]") {
            return Ok(Some((kind, Vec::new())));
        }
    } else if !literal.is_leaf() || !matches!(literal.lit, ast::LitKind::LitInt | ast::LitKind::LitFloat | ast::LitKind::LitBool)
        || !accepts_literal(target)
    {
        return Ok(None);
    }
    let bytes = lower::field_body(&kind, Some(literal), |name| external.parent(name))
        .map_err(|error| format!("TypeError: {kind}: {error}"))?;
    Ok(Some((kind, bytes)))
}

fn check_fixed_path(function: &str, parameter: &Param, actual: &str) -> Result<(), String> {
    if let Some(required) = parameter.fixed_path() {
        if actual != required {
            return Err(format!("{function}: 固定路径 {required} 必须显式绑定原键，实际为 {actual}"));
        }
    }
    Ok(())
}

fn array_operand_type<'a>(operation: &str, outputs: &'a [String], index: usize, count: usize) -> Option<&'a str> {
    match operation {
        "ndarray/_set" if index + 1 < count => Some("int64"),
        "ndarray/_set" | "ndarray/_fill" => outputs.first()?.split_once(']').map(|(_, element)| element),
        _ => None,
    }
}

fn check_call_arguments(
    instruction: &Instruction,
    signatures: &lower::SigTable,
    external: &mut Externals,
    mut bind_string: impl FnMut(usize, &str),
    slot_type: impl Fn(&str) -> String,
    outputs: &mut [String],
) -> Result<(), String> {
    let Some(expression) = instruction.expr.as_ref() else { return Ok(()) };
    let function = expression.call_kind == ast::CallKind::Rwfunc;
    let (operation, reads) = instruction.flat();
    let name = instruction_name(expression, &operation);
    if expression.call_kind == ast::CallKind::Syntax && operation == "branch" {
        let condition = &reads[0];
        let kind = slot_type(condition);
        let actual = if condition.starts_with('*') { lower::deref_value_type(&kind) } else { &kind };
        if actual != "bool" && !matches!(condition.as_str(), "true" | "false") {
            return Err(format!("分支条件 {condition} 必须是 bool"));
        }
        return Ok(());
    }
    for (index, key) in instruction.writes.iter().enumerate() {
        if key == "_" { continue; }
        if reads.contains(key) {
            return Err(format!("{name}: key {} cannot be both input and output. Use one read/write output", physical_local(key)));
        }
        if instruction.writes[..index].contains(key) {
            return Err(format!("{name}: duplicate write key {} at output {}", physical_local(key), index + 1));
        }
    }
    if instruction.changes_langtype() { return Ok(()); }
    if expression.op == ast::ABSOLUTE_STACK_KEY_OP {
        let [output] = outputs else { return Err(format!("{name} 需要一个指针写参")) };
        let kind = slot_type(&reads[0]);
        if kind.is_empty() || instruction.writes[0] == "_" {
            return Err(format!("{name} 需要有确定类型的栈变量和一个指针写参"));
        }
        let pointer = format!("*{kind}");
        let target = output.as_str();
        if !target.is_empty() && target != pointer {
            return Err(format!("{name}: cannot assign {pointer} to {target}"));
        }
        *output = pointer;
        return Ok(());
    }
    if expression.op == "kvlang/resolvekey" && reads.len() == 2 {
        if let Some(expected) = lower::container_key_type(&slot_type(&reads[0])) {
            let key = &reads[1];
            let actual = if key.starts_with('"') && expected.starts_with("[]char/") {
                bind_string(1, &expected);
                expected.clone()
            } else {
                let literal = lower::literal_slot_type(key);
                if literal.is_empty() { slot_type(key) } else { literal }
            };
            let actual = if key.starts_with('*') { lower::deref_value_type(&actual) } else { &actual };
            if !lower::value_matches(&expected, actual) {
                return Err(format!("TypeError: map key {} has type {actual}, expected {expected}", physical_local(key)));
            }
        }
    }
    if !signatures.contains_key(&name) { external.get(&name); }
    let signature = match signatures.get(&name) {
        Some(signature) => signature,
        None => match external.cache.get(&name).and_then(Option::as_ref) {
            Some(StoreCallee::DefRwkernel(signature) | StoreCallee::Rwfunc(signature)) => signature,
            None if reads.iter().chain(&instruction.writes).any(|slot| slot == "_") => {
                return Err(format!("{name}: _ requires an optional parameter"));
            }
            None => return Ok(()),
        },
    };
    if name == "_copy" {
        let ([source], [target]) = (&reads[..], outputs) else {
            return Err("_copy requires one input and one output".into());
        };
        if source == "_" || instruction.writes[0] == "_" {
            return Err("_copy: _ requires an optional parameter".into());
        }
        let actual = if source.starts_with('"') && target.starts_with('[') && lower::is_string_kind(target) {
            target.clone()
        } else if let Some((kind, _)) = adapted_literal_slot(instruction, 0, source, None)? {
            kind
        } else {
            let literal = lower::literal_slot_type(source);
            if literal.is_empty() { slot_type(source) } else { literal }
        };
        let actual = if source.starts_with('*') { lower::deref_value_type(&actual) } else { &actual };
        if target.is_empty() { actual.clone_into(target); }
        if !lower::read_matches("[]bit", actual, false, |key| external.parent(key))
            || !lower::value_matches(target, actual) || super::langtype::bit_width(target).is_some()
        {
            return Err(format!("_copy: TypeError: cannot copy {actual} to {target}, expected identical xvalue types"));
        }
        return Ok(());
    }
    let count = signature.params.len();
    let fixed = count - usize::from(signature.dynamic());
    if reads.len() < fixed || (!signature.dynamic() && reads.len() != count) {
        return Err(format!("TypeError: {name} expects {fixed} fixed inputs, got {}", reads.len()));
    }
    let presence = expression.call_kind == ast::CallKind::Syntax && matches!(name.as_str(), "_eq" | "_neq")
        && reads.get(1).is_some_and(|right| right == "None");
    let element = match (name.as_str(), &*outputs) {
        ("ndarray/_at", _) => Some(super::langtype::indexed_element(&slot_type(&reads[0]), &reads[1..])?.to_owned()),
        ("ndarray/_set", [array]) => {
            let Some((_, indices)) = reads.split_last() else { return Err("ndarray/_set: TypeError: missing value".into()) };
            super::langtype::indexed_element(array, indices)?;
            None
        }
        _ => None,
    };
    let parameters = signature.params.iter().take(fixed).chain(signature.params[fixed..].iter().cycle());
    for (index, (read, parameter)) in reads.iter().zip(parameters).enumerate() {
        check_fixed_path(&name, parameter, read)?;
        if read == "None" && !presence {
            return Err(format!("{name}: read {} requires a bound key, got None", index + 1));
        }
        if read == "_" {
            if !parameter.optional {
                return Err(format!("{name}: read {} requires a key, only optional allows _", index + 1));
            }
            continue;
        }
        let raw = parameter.declared_type();
        let operand = array_operand_type(&name, outputs, index, reads.len());
        let expected = operand.unwrap_or_else(|| lower::deref_value_type(&raw));
        let mut literal = lower::literal_slot_type(read);
        if read.starts_with('"') {
            if let Some(kind) = lower::string_literal_type(expected) {
                bind_string(index, kind);
                literal = kind.to_owned();
            }
        }
        let actual = if presence {
            "bool".to_owned()
        } else if let Some((kind, _)) = adapted_literal_slot(instruction, index, read, operand)? {
            kind
        } else if literal.is_empty() {
            slot_type(read)
        } else {
            literal
        };
        let actual = if !function && read.starts_with('*') { lower::deref_value_type(&actual) } else { &actual };
        if actual.is_empty() {
            lower::check_group_name(read, expected)?;
        }
        if !lower::read_matches(expected, actual, function, |name| external.parent(name)) {
            let label = if parameter.name.is_empty() { (index + 1).to_string() } else { parameter.name.clone() };
            return Err(format!("{name}: TypeError: cannot pass {actual} to {expected} (parameter {label})"));
        }
    }
    if instruction.writes.len() != signature.returns.len() {
        let rule = match signature.readable_output() {
            Some(index) => format!("写参 {} 可读，请在 -> 后用括号列出全部写实参", index + 1),
            None if signature.returns.is_empty() => "没有写参，只能独立调用".to_owned(),
            None => "写参全部只写，请在 = 左侧列出全部写实参".to_owned(),
        };
        return Err(format!("{name}: 需要 {} 个写实参，实际 {} 个。{rule}", signature.returns.len(), instruction.writes.len()));
    }
    for (index, (write, parameter)) in instruction.writes.iter().zip(&signature.returns).enumerate() {
        check_fixed_path(&name, parameter, write)?;
        if write == "_" {
            if !parameter.optional {
                return Err(format!("{name}: write {} requires a key, only optional allows _", index + 1));
            }
            continue;
        }
        let raw = parameter.declared_type();
        let result = match name.as_str() {
            "_add" | "_sub" | "_mul" | "_div" | "_neg" if !instruction.operand_kind.is_empty() => &instruction.operand_kind,
            _ => element.as_deref().unwrap_or_else(|| lower::deref_value_type(&raw)),
        };
        let destination = slot_type(write);
        let destination = if function { &destination } else { lower::deref_value_type(&destination) };
        if destination.is_empty() {
            lower::check_group_name(write, result)?;
        }
        if parameter.reads_output() && result.split('|').any(|kind| kind.starts_with("[+]"))
            && !lower::deref_value_type(destination).starts_with("[+]")
        {
            return Err(format!("{name}: TypeError: read/write output {} requires a variable-rank array [+]", physical_local(write)));
        }
        if result == "struct" {
            if !super::langtype::valid_structref(destination) {
                return Err(format!("{name}: 写槽 {} 必须声明具体结构体类型，例如 p/:Point/", physical_local(write)));
            }
            continue;
        }
        let array = outputs[index].starts_with('[') && destination.starts_with('[') && !destination.contains('|');
        if lower::value_matches(result, destination) {
            if array { destination.clone_into(&mut outputs[index]); }
            continue;
        }
        if array && !parameter.reads_output() {
            let mut shapes = result.split('|').filter(|kind| kind.starts_with('[') && lower::value_matches(destination, kind));
            if let (Some(shape), None) = (shapes.next(), shapes.next()) {
                shape.clone_into(&mut outputs[index]);
                continue;
            }
        }
        return Err(format!("{name}: TypeError: cannot write {result} to {destination} (result {})", index + 1));
    }
    Ok(())
}

pub(crate) fn instruction_name(expression: &Expr, operation: &str) -> String {
    match expression.call_kind {
        ast::CallKind::Rwfunc | ast::CallKind::Rwkernel => expression.call_name(),
        ast::CallKind::Syntax => symbol::rwkernel_instruction_prefixed_name(
            &symbol::semantic_rwkernel_name(operation),
        ),
    }
}

fn visit_instruction<'a>(
    mut emit: impl FnMut(i32, Cell) -> Result<(), String>,
    string_literal: impl Fn(usize) -> Option<&'a str>,
    s: &Instruction,
    outputs: &[String],
    labels: &HashMap<String, i32>,
    declared: &HashMap<String, String>,
    declared_source: &HashMap<String, String>,
    type_sets: &HashMap<String, Vec<String>>,
    structs: &lower::StructTable,
    params: &HashMap<String, String>,
    param_langtype: &HashMap<String, String>,
    source_langtypes: &lower::SourceLangtypes,
    stable: &HashMap<String, String>,
) -> Result<(), String> {
    let Some(expression) = &s.expr else {
        return Ok(());
    };
    let (operation, mut reads) = s.flat();
    let opcode = instruction_name(expression, &operation);
    match opcode.as_str() {
        "_goto" if reads.len() == 1 => {
            reads[0] = resolve_label(labels, &reads[0], &opcode)?.to_string();
        }
        "_branch" if reads.len() == 3 => {
            reads[1] = resolve_label(labels, &reads[1], &opcode)?.to_string();
            reads[2] = resolve_label(labels, &reads[2], &opcode)?.to_string();
        }
        "_goto" | "_branch" => return Err(format!("{opcode}: bad arity {}", reads.len())),
        _ => {}
    }
    let input_type = |name: &str| {
        read_slot_type(
            name, param_langtype, source_langtypes, declared, declared_source, type_sets, structs, stable,
        )
    };
    let target_type = if opcode == "_copy" && s.writes.len() == 1 {
        outputs[0].as_str()
    } else {
        ""
    };

    let indirect = reads.iter().chain(&s.writes).any(|key| {
        let path = param_slot(params, key);
        path.starts_with('*') || path.contains('/') || input_type(key).starts_with(['*', '@'])
    });
    let mut flags = if indirect { kvkind::INDIRECT_BINDINGS } else { 0 };
    if reads.last().is_some_and(|read| Some(read) == source_langtypes.variadic.as_ref()) {
        flags |= kvkind::FORWARD_READS;
    }
    emit(0, Cell::Call(expression.call_kind == ast::CallKind::Rwfunc, &opcode,
                       reads.len() as i32, s.writes.len() as i32, flags, s.pos))?;
    for (j, r) in reads.iter().enumerate() {
        let rv = param_slot(params, r);
        let column = -(j as i32 + 1);
        if opcode == "_isnullptr" {
            let coordinate = params.get(r).ok_or_else(|| format!("isnullptr: unknown parameter {r}"))?;
            emit(column, Cell::Slot(&coordinate[1..], "", 0))?;
            continue;
        }
        let operand = array_operand_type(&opcode, outputs, j, reads.len());
        if let Some((kind, raw)) = adapted_literal_slot(s, j, rv, operand)? {
            emit(column, Cell::Literal(&kind, &raw))?;
            continue;
        }
        if r == "None" {
            let ty = match opcode.as_str() {
                "_copy" if s.writes.len() == 1 => outputs[0].clone(),
                "_eq" | "_neq" => {
                    let other = reads
                        .get(if j == 0 { 1 } else { 0 })
                        .ok_or_else(|| format!("{opcode}: None 比较缺少另一侧操作数"))?;
                    let ty = input_type(other);
                    if ty.is_empty() {
                        return Err(format!("{opcode}: 无法判定空引用比较的类型——另一侧 `{other}` 没有具体类型"));
                    }
                    if !lower::is_none_comparable(&ty) {
                        return Err(format!("{opcode}: 无法与 None 比较——另一侧 `{other}` 的类型 `{ty}` 不在判空能力面内"));
                    }
                    if ty.starts_with(['*', '/']) { ty } else { format!("*{ty}") }
                }
                _ => String::new(),
            };
            let reference = if ty.starts_with(['*', '/']) { &ty[..] } else { "" };
            emit(column, Cell::Literal(reference, &[]))?;
            continue;
        }
        let ty = input_type(r);
        let literal_type = if opcode == "_copy" {
            target_type
        } else {
            string_literal(j).unwrap_or("")
        };
        visit_slot(rv, &ty, literal_type, |cell| emit(column, cell))?;
    }
    for (j, w) in s.writes.iter().enumerate() {
        let orig = w.as_str();
        let wv = param_slot(params, orig);
        visit_slot(wv, &outputs[j], "", |cell| emit(j as i32 + 1, cell))?;
    }
    Ok(())
}

fn inst_is_terminator(inst: &Instruction) -> bool {
    match &inst.expr {
        Some(e) if e.is_leaf() => e.val == "return",
        Some(e) => matches!(e.op.as_str(), "return" | "goto" | "branch"),
        None => false,
    }
}

fn resolve_label(labels: &HashMap<String, i32>, name: &str, opcode: &str) -> Result<i32, String> {
    labels
        .get(name)
        .copied()
        .ok_or_else(|| format!("{opcode}: unknown label {name:?}"))
}

fn undefined_call(op: &str) -> String {
    if op.contains('/') {
        return format!("未定义函数 {op}，请先登记被调函数");
    }
    format!("未定义函数 {op}：未给出被调函数的完整路径（写 `包名/函数名`）")
}

fn adapted_literal_slot(instruction: &Instruction, index: usize, text: &str, operand: Option<&str>) -> Result<Option<(String, Vec<u8>)>, String> {
    let kind = instruction.expr.as_ref().and_then(|expression| expression.args.get(index))
        .filter(|argument| argument.integer_constant().is_some())
        .map_or(operand.unwrap_or(&instruction.operand_kind), |argument| argument.op.as_str());
    if kind.starts_with('*') {
        let path = text.strip_prefix('"').ok_or_else(|| format!("指针值需要双引号: {text}"))?;
        return Ok(Some((kind.to_owned(), ffi::binary_path(path)?)));
    }
    if !text.trim_start_matches('-').starts_with(|c: char| c.is_ascii_digit()) {
        return Ok(None);
    }
    let numeric = if text.contains('.') { builtin::float_format(kind).is_some() } else { builtin::is_int_kind(kind) };
    if !numeric {
        return Ok(None);
    }
    Ok(Some((kind.to_string(), builtin::number_body(text, kind)?)))
}

fn visit_slot(
    value: &str,
    ty: &str,
    target_char: &str,
    emit: impl FnOnce(Cell) -> Result<(), String>,
) -> Result<(), String> {
    if !is_literal(value) || value.starts_with('/') {
        return emit(Cell::Slot(value, ty, 0));
    }
    if let Some(text) = value.strip_prefix('"') {
        let element = target_char.split_once(']').map_or(target_char, |(_, base)| base);
        let kind = if kvkind::is_char_kind(element) { element } else { kvkind::KIND_CHAR };
        if kind == "char/ascii" && !text.is_ascii() {
            return Err("ASCII 字符串字面量只能包含 ASCII 字符".to_string());
        }
        if target_char.starts_with("[]char/") {
            return emit(Cell::Characters(text, kind, target_char));
        }
        let length = if kind == "char/utf32" { text.chars().count() } else { text.len() };
        return emit(Cell::Characters(text, kind, &format!("[{length}]{kind}")));
    }
    if matches!(value, "true" | "false") {
        return emit(Cell::Literal("bool", &[u8::from(value == "true")]));
    }
    let kind = builtin::number_langtype(value);
    emit(Cell::Literal(kind, &builtin::number_body(value, kind)?))
}

fn is_literal(s: &str) -> bool {
    if s.is_empty() {
        return false;
    }
    let b = s.as_bytes();
    b[0] == b'"'
        || b[0] == b'/'
        || s == "true"
        || s == "false"
        || b[0].is_ascii_digit()
        || (b[0] == b'-' && s.len() > 1)
}


fn frame_dirs(kv: &mut Kv, root: &str) -> Vec<String> {
    let mut v: Vec<(u32, String)> = kv
        .list(&format!("{root}/"), false, false)
        .into_iter()
        .filter_map(|n| {
            let t = n.strip_suffix('/')?.strip_prefix("@uint32:")?;
            t.parse::<u32>()
                .ok()
                .map(|k| (k, format!("{root}/@uint32:{t}")))
        })
        .collect();
    v.sort();
    v.into_iter().map(|(_, p)| p).collect()
}

fn clip(s: String) -> String {
    let n = s.chars().count();
    if n <= kvkind::DISPLAY_LIMIT {
        return s;
    }
    let mut out: String = s.chars().take(kvkind::DISPLAY_LIMIT).collect();
    out.push('…');
    out
}

fn pc_of(kv: &mut Kv, key: &str) -> Result<(u32, u32), String> {
    let d = kv.get_one(key);
    if d.is_empty() {
        return Err(format!("{key}: pc 缺失"));
    }
    let body = crate::ffi::xh_body_slice(&d);
    if ffi::wire_langtype(&d).as_deref() != Some("[2]uint32") || body.len() != 8 {
        return Err(format!("{key}: 需要 [2]uint32 执行位置"));
    }
    let stackid = u32::from_le_bytes([body[0], body[1], body[2], body[3]]);
    let s0 = u32::from_le_bytes([body[4], body[5], body[6], body[7]]);
    Ok((stackid, s0))
}

fn plain_of(kv: &mut Kv, key: &str) -> String {
    let d = kv.get_one(key);
    if d.is_empty() {
        return String::new();
    }
    let lt = kv.langtype_of(key);
    let k = kvkind::kind(&d, &lt);
    if kvkind::is_ptr(&d, &lt) {
        kvkind::ptr_target(&d).unwrap_or_default()
    } else if lt.is_empty() || kvkind::is_char_kind(&k) {
        kvkind::value_string(&d)
    } else {
        let s = kvkind::display(&d, &lt);
        if s == "None" {
            String::new()
        } else {
            s
        }
    }
}

pub fn printstack(kv: &mut Kv, vid: u64) -> String {
    if vid == 0 {
        return "error: printstack requires vid".to_string();
    }
    let root = format!("/vthread/@uint64:{vid}");
    let status = plain_of(kv, &format!("{root}/‥status"));
    let pc = pc_of(kv, &format!("{root}/‥pc"));
    let emsg = plain_of(kv, &format!("{root}/‥error"));
    let frames = frame_dirs(kv, &root);
    let mut out = String::new();
    out.push_str(&format!(
        "vthread {vid} status={status} frames={}\n",
        frames.len()
    ));
    if !emsg.is_empty() {
        out.push_str(&format!("error: {emsg}\n"));
    }
    match &pc {
        Ok((stackid, s0)) => out.push_str(&format!("pc: stackid={stackid} s0={s0}\n")),
        Err(message) => out.push_str(&format!("pc: error: {message}\n")),
    }
    let current = pc.as_ref().ok().map(|(stack, _)| format!("{root}/@uint32:{stack}"));
    for f in &frames {
        let stackid = f.rsplit(':').next().unwrap();
        let lib = plain_of(kv, &format!("{f}/‥lib"));
        out.push_str(&format!("frame {stackid} {lib}\n"));
        for key in ["‥callpc", "‥returnpc"] {
            let full = format!("{f}/{key}");
            if kv.get_one(&full).is_empty() {
                continue;
            }
            match pc_of(kv, &full) {
                Ok((stackid, s0)) => {
                    out.push_str(&format!("  {key} = stackid={stackid} s0={s0}\n"))
                }
                Err(message) => out.push_str(&format!("  {key} = error: {message}\n")),
            }
        }
        let mut names = kv.list(&format!("{f}/"), true, true);
        names.sort();
        for n in names {
            if n.starts_with('‥') || n == "@[2]int32:0,0" {
                continue;
            }
            let is_arg = n.starts_with("@[2]int32:0,");
            let mut cur_key = format!("{f}/{n}");
            let mut v = kv.get_one(&cur_key);
            if is_arg {
                for _ in 0..2 {
                    if !kvkind::is_ptr(&v, &kv.langtype_of(&cur_key)) {
                        break;
                    }
                    let Some(target) = kvkind::ptr_target(&v) else { break };
                    cur_key = target;
                    v = kv.get_one(&cur_key);
                }
            }
            let v = kvkind::display(&v, &kv.langtype_of(&cur_key));
            out.push_str(&format!("  {} = {}\n", keytree::display_member(&n), clip(v)));
        }
        if let (true, Ok((_, pc_s0))) = (current.as_ref() == Some(f), &pc) {
            let opcode = kv.get_one(&format!("{}@[2]int32:{pc_s0},0", keytree::lib_text_dir(&lib)));
            let lt = ffi::wire_langtype(&opcode).unwrap_or_default();
            let kind = kvkind::kind(&opcode, &lt);
            let v = if kind == "rwkernel" || kind == "rwfunc" {
                format!("{kind}:{}", kvkind::rwkernel_sig(&opcode))
            } else {
                kvkind::display(&opcode, &lt)
            };
            out.push_str(&format!("  cur = {}\n", clip(v)));
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn roundtrip(src: &str) {
        let once = format(src).unwrap_or_else(|e| panic!("format: {e}\nsrc:\n{src}"));
        assert!(vet(&once).is_ok(), "formatted must vet:\n{once}");
        assert_eq!(format(&once).unwrap(), once, "idempotent fail:\n{once}");
    }

    #[test]
    fn preserve_escaped_string_values() {
        let source = r#"def controls() -> () { println("A\0B\nC\tD\\0E") }"#;
        let formatted = format(source).unwrap();
        assert!(formatted.contains(r#""A\0B\nC\tD\\0E""#));
        assert_eq!(format(&formatted).unwrap(), formatted);
    }

    #[test]
    fn format_one_element_and_fill_arrays() {
        let source = "lib shapes/ { def values() -> () { x:int64 = 2\na:[1]int64 = [3]\nb:[1]int64 = [-x]\nc:[4]int64 = [7...] } }";
        roundtrip(source);
    }

    #[test]
    fn format_preserves_lib() {
        let nested = "lib 数学/ { lib 几何/ { def area() -> () {} } }";
        let flat = "lib 数学/几何/{ def area() -> () {} }";
        let formatted = format(flat).unwrap();
        assert_eq!(formatted, format(nested).unwrap());
        assert!(formatted.ends_with("\n\t\t}\n\t}\n}"), "{formatted}");
        roundtrip(flat);
        roundtrip("lib http/ {\n\tdef get(*[]char/utf32 #url) -> (*[]char/utf32 #resp) {\n\t\thttp/call(\"GET\", \"\", *url, \"\") -> (*resp)\n\t}\n}\n");
        roundtrip("lib byteseek/ {\nlib session/ {\nlib s1/ {\ndef main() -> () {\ns:int64 = 3 + 4\nprintln(s)\n}\n}\n}\n}\nmain()\n");
    }

    #[test]
    fn null_literal_rejected() {
        assert!(vet("lib t/ {\ndef main() -> () {\nx = null\n}\n}\n").is_err());
        assert!(vet("lib t/ {\ndef main() -> () {\nprintln(null)\n}\n}\n").is_err());
        assert!(vet("lib t/ {\ndef main() -> () {\nx:*int64 = None\n}\n}\n").is_ok());
        assert!(vet("lib t/ {\ndef main() -> () {\nx:[]char/utf32 = \"null\"\n}\n}\n").is_ok());
    }

    struct TestLibrary(String);

    impl Drop for TestLibrary {
        fn drop(&mut self) {
            ffi::remove_test_store(&self.0);
        }
    }

    fn register(library: &mut Kv, signature: &str) {
        let definition = parser::parse_rwkernel_declaration(signature).unwrap();
        declare_rwkernel(library, &definition.sig, true).unwrap();
    }

    fn test_library(name: &str) -> (TestLibrary, Kv) {
        let store = TestLibrary(ffi::test_dsn(name));
        ffi::remove_test_store(&store.0);
        let mut library = Kv::conn(&store.0);
        init_dirs(&mut library).unwrap();
        (store, library)
    }

    #[test]
    fn library_names_require_a_trailing_slash() {
        let (_store, mut library) = test_library("library-suffix");
        for (source, name) in [
            ("lib mylib { def add() -> () {} }", "mylib"),
            ("lib math/geometry {}", "math/geometry"),
            ("lib math/ { lib geometry {} }", "geometry"),
        ] {
            let error = compile(&mut library, source).unwrap_err();
            assert!(error.contains(&format!("请写 lib {name}/")), "{error}");
        }
        assert!(library.get_one("/lib/mylib/add/").is_empty());
        for source in ["lib mylib / {}", "lib mylib// {}", "lib mylib/ / {}"] {
            assert!(format(source).is_err(), "{source}");
        }
    }

    #[test]
    fn nested_lib_layout_and_merge() {
        let (_store, mut kv) = test_library("nested");

        compile(
            &mut kv,
            "lib a/ {\nlib b/ {\ndef f() -> (*int64 #r) {\n*r = 1\n}\n}\n}\n",
        )
        .unwrap();
        let dir = kv.get_one("/lib/a/b/f/");
        assert_eq!(kvkind::kind(&dir, &kv.langtype_of("/lib/a/b/f/")), "rwfunc");
        assert_eq!(ffi::xh_len(&dir), 0);
        assert_eq!(
            kvkind::kind(
                &kv.get_one("/lib/a/b/f/.text/@[2]int32:0,0"),
                &kv.langtype_of("/lib/a/b/f/.text/@[2]int32:0,0")
            ),
            "rwfunc"
        );
        let anchor = kv.get_one("/lib/a/b/f/.text/@[2]int32:0,0");
        assert!(!kvkind::body(&anchor).is_empty());
        let printed = printlib(&mut kv, "/lib/a/");
        assert!(printed.starts_with("lib a/ {\n    lib b/ {"), "{printed}");

        let flat = "lib a/c/ { def g() -> (*int64 #g) { *g = 2 } }";
        compile(&mut kv, &format(flat).unwrap()).unwrap();
        assert_eq!(
            kvkind::kind(
                &kv.get_one("/lib/a/b/f/.text/@[2]int32:0,0"),
                &kv.langtype_of("/lib/a/b/f/.text/@[2]int32:0,0")
            ),
            "rwfunc",
            "b/f 应保留"
        );
        assert_eq!(
            kvkind::kind(
                &kv.get_one("/lib/a/c/g/.text/@[2]int32:0,0"),
                &kv.langtype_of("/lib/a/c/g/.text/@[2]int32:0,0")
            ),
            "rwfunc"
        );
    }

    #[test]
    fn sub_arity_contract() {
        assert!(check_sub_arity("sub", 2, 1).is_ok());
        assert!(check_sub_arity("sub", 1, 1).is_err());
        assert!(check_sub_arity("sub", 2, 0).is_err());
        assert!(check_sub_arity("-", 1, 1).is_ok());
    }

    #[test]
    fn call_slots_use_target_type() {
        let (_store, mut kv) = test_library("call_kind");
        compile(&mut kv, "def caller() -> () {\ny:int64 = callee(1)\nstdio/_writeerror(\"\", \"\", y)\n}\ndef callee(*int64 #x) -> (*int64 #r) {\n*r = *x\n}\n").unwrap();
        assert_eq!(
            kvkind::kind(
                &kv.get_one("/lib/caller/.text/@[2]int32:1,0"),
                &kv.langtype_of("/lib/caller/.text/@[2]int32:1,0")
            ),
            "rwfunc"
        );
        assert_eq!(
            kvkind::counts(&kv.get_one("/lib/caller/.text/@[2]int32:1,0")),
            (1, 1, false)
        );
        assert_eq!(
            kvkind::kind(
                &kv.get_one("/lib/caller/.text/@[2]int32:2,0"),
                &kv.langtype_of("/lib/caller/.text/@[2]int32:2,0")
            ),
            "rwkernel"
        );
        assert_eq!(
            kvkind::counts(&kv.get_one("/lib/caller/.text/@[2]int32:2,0")),
            (3, 0, false)
        );
        compile(&mut kv, "def later() -> () {\ny:int64 = callee(1)\n}\n").unwrap();
        assert_eq!(
            kvkind::kind(
                &kv.get_one("/lib/later/.text/@[2]int32:1,0"),
                &kv.langtype_of("/lib/later/.text/@[2]int32:1,0")
            ),
            "rwfunc"
        );
        compile(
            &mut kv,
            "lib p/ {\ndef caller() -> () {\np/target()\n}\ndef target() -> () {}\n}\n",
        )
        .unwrap();
        assert_eq!(
            kvkind::kind(
                &kv.get_one("/lib/p/caller/.text/@[2]int32:1,0"),
                &kv.langtype_of("/lib/p/caller/.text/@[2]int32:1,0")
            ),
            "rwfunc"
        );
    }

    #[test]
    fn definition_kind_uses_the_last_name_segment() {
        let source = r##"lib _geometry/ {
    def Point/ { x:int64=0 }
    def read(*Point/ #p) -> (*int64 #result) { *result = (*p)/x }
}"##;
        let (file, errors) = parser::parse_code(source).unwrap();
        assert!(!parser::has_errors(&errors));
        assert_eq!(file.structs[0].name, "Point/");
        assert_eq!(file.funcs[0].sig.name, "read");
        let declaration = parser::parse_rwkernel_declaration("def _geometry/_zero() -> (int64 #result)").unwrap();
        assert_eq!(declaration.sig.name, "_geometry/_zero");
        roundtrip(source);
        roundtrip("def init() -> () {}");
        assert!(format("def init() -> () {}").unwrap().starts_with("def init("));
        for source in [
            "struct Point { x:int64=0 }",
            "struct Point/ { x:int64=0 }",
            "lib geometry/ { struct Point/ {} }",
            "def Point {}",
            "def geometry/../Point/ {}",
            "lib ../ { def Point/ {} }",
            "lib geometry/ { lib ./ { def Point/ {} } }",
            "def f() -> () { ./point() }",
            "def f() -> () { 0123() }",
            "def f() -> () { \"Point\"() }",
            "def name() = () {}",
            "def name() -> {}",
            "def name() {}",
            "def f() -> () { p/:geometry/_Point = {} }",
            "def f() -> () { consume(geometry/_Point{}) }",
            "def Point/() -> () {}",
            "def _Point/ {}",
            "def geometry/_Point/ {}",
            "def geometry/ Point() -> () {}",
            "def Point/ { x:int64 x:int64 }",
            "def Point/ {}\ndef Point/ {}",
            "def Point/ {}\ndef Point() -> () {}",
            "def Point/ {}\ndef f() -> () { Point() }",
            "def init() -> () {}\nprintln(1)",
            "def shape/Point() -> () {}\ndef f() -> () { p/:shape/Point/ = {} }",
            "def Box/ { point/:create={} }\ndef create() -> () {}",
            "def Point/ { +:int64 }",
            "def Point/ { x:int64= }",
            "def Point/ { m/:'bad'int64 }",
            "def Point/ { p/:/lib/P }",
            "def f() -> () { p/:Point/ = }",
            "def f() -> () { p/:Point/ = Other{x=2} }",
            "def f() -> () { p/:Point/ = {x=} }",
            "def f() -> () { p/:Point/ = {x=1 x=2} }",
            "def f() -> () { p/:Point/ = {x=1 y 2} }",
            "def f() -> () { for (p:Point/ in {1 2}) {} }",
        ] {
            assert!(vet(source).is_err(), "{source}");
        }
    }

    #[test]
    fn missing_positions_do_not_shift_group_bindings() {
        let point = "def Point/ { x:int64=0 }";
        for signature in [
            "(,*Point/ #a) -> ()", "(*Point/ #a,,*Point/ #b) -> ()",
            "() -> (*Point/ #a,)", "(optional) -> ()", "() -> (inplace)",
            "(*() #a) -> ()", "(*... #a) -> ()", "(*Point/ #a) -> (*Point/ #a)",
        ] {
            assert!(vet(&format!("{point}\ndef f{signature} {{}}")).is_err(), "{signature}");
        }
        for instruction in [
            "assign(,p)", "assign(p,,q)", "assign(p,)", "assign(p q)",
            "p/:Point/ =", "() = assign()", "= assign()", ",p/:Point/ = assign()",
            "(p/:Point/,,q/:Point/) = assign()", "p/:Point/, = assign()",
        ] {
            let source = format!("{point}\ndef f() -> () {{ {instruction} }}");
            assert!(vet(&source).is_err(), "{instruction}");
            assert!(format(&source).is_err(), "{instruction}");
        }
        roundtrip(&format!("{point}\ndef assign(optional *Point/ #input) -> (optional *Point/ #output) {{}}\ndef f() -> () {{ _ = assign(_) }}"));
        let invalid = "def f(\n    *(Point/) #input\n) -> (\n    *int64 #input\n) {}";
        let (_, diagnostics) = parser::parse_code(invalid).unwrap();
        assert_eq!(diagnostics.len(), 1);
        assert_eq!(diagnostics[0].pos.line, 4);
        assert!(diagnostics[0].message.contains("appears in both"));
    }

    #[test]
    fn arrow_binds_readable_outputs_and_assignment_keeps_write_only_outputs() {
        roundtrip("def pair(*int64 #a) -> (*int64 #x, *int64 #y) {\n*x, *y = *a, *a + 1\n}\ndef test() -> () {\n(x:int64, y:int64) = pair(4)\nprintln(\"a -> b\", x, y)\n}");
        roundtrip("def Point/ { x:int64=0 }\ndef write(*int64 #n) -> (*int64 #out, *Point/ #p) { *out, (*p)/x = *n, *n + 1 }");
        assert!(parser::parse_rwkernel_declaration("def _identity(int64 #x) -> (int64 #y)").is_ok());
        assert!(parser::parse_rwkernel_declaration("def _identity(int64 #x) = (int64 #y)").is_err());
        for source in [
            "1 -> x:int64",
            "lib a/ { 1 -> /a }",
            "def f() = () {}",
            "def f() -> () { read()->x:int64 }",
            "def f() -> () { x:int64 = 1 -> y:int64 }",
            "def f() -> (*int64 #x) { 1, 2 -> *x, y:int64 }",
            "def f() -> () { x:int64 = 1\n xvalue/_setlangtype() -> x:float64 }",
        ] {
            assert!(vet(source).is_err(), "{source}");
            assert!(format(source).is_err(), "{source}");
        }
        roundtrip("def increment(*int64 #step) -> (*int64 #count) { *count = *count + *step }\ndef test() -> () {\nx:int64 = 1\nincrement(2) -> (x)\nprintln(_max(x, 0))\n}");
        for (line, diagnostic) in [
            ("1 -> (x:int64)", "目标 = 表达式"),
            ("read() -> x:int64", "写实参列表须加圆括号"),
            ("print(4) -> ()", "没有写参时直接调用"),
            ("1, 2 -> (x:int64, y:int64)", "目标 = 表达式"),
            ("a/{k} -> (x:int64)", "目标 = 表达式"),
        ] {
            let source = format!("def f() -> () {{\n{line}\nz:int64\n}}");
            let (_, diagnostics) = parser::parse_code(&source).unwrap();
            assert_eq!(diagnostics.len(), 2, "{line}: {diagnostics:?}");
            assert_eq!(diagnostics[0].pos.line, 2);
            assert!(diagnostics[0].message.contains(diagnostic), "{line}: {diagnostics:?}");
            assert_eq!(diagnostics[1].pos.line, 3);
            assert!(diagnostics[1].message.contains("缺少初值"));
        }
    }

    #[test]
    fn group_declarations_survive_formatting() {
        let source = r#"def geometry/Point/ { x:int64=0 }
def Record/ { point/:geometry/Point/={}; values/:'int64'int64={}; next:*Record/=None }
def consume(*geometry/Point/ #point) -> () {}
def f() -> () {
    point/:(geometry/Point/) = {x=4}
    point/ = geometry/Point/ {x=5}
    consume(geometry/Point/ {x=6})
    value:int64 = point/x
    counts/:('int64'int64) = {}
    counts/{value} = value
    result:int64 = counts/4
    table/:'int64'geometry/Point/ = {}
    table/1/:geometry/Point/ = {x=7}
    table/{value}/:geometry/Point/ = {x=8}
    table/{-1}/:geometry/Point/ = geometry/Point/ {x=9}
    previous:int64 = table/-1/x
    named/:'[]char/utf8'geometry/Point/ = {}
    named/"a-b"/:geometry/Point/ = {}
    coordinate:int64 = named/"a-b"/x
    named/"x y"/:geometry/Point/ = {}
}"#;
        roundtrip(source);
        let formatted = format(source).unwrap();
        for expected in ["def geometry/Point/", "def Record/", "point/:", "values/:", "next:*", "counts/:", "point/x",
            "consume(geometry/Point/ {", "table/1/:", "table/{value}/:"] {
            assert!(formatted.contains(expected), "{formatted}");
        }
    }

    #[test]
    fn group_arguments_keep_the_callers_keys() {
        let (_store, mut library) = test_library("group-arguments");
        let definitions = "def Point/ { x:int64=0 }
def transfer(*Point/ #p) -> (*Point/ #q) { (*q)/x = (*p)/x }";
        let relay = "def relay(*Point/ #p) -> (*Point/ #q) { *q/ = transfer(*p/) }";
        let caller = "def use_groups() -> () {
    data:int64 = 3
    data/:Point/ = {x=4}
    target/:Point/ = relay(data/)
    target:int64 = data
}";
        let source = format!("{definitions}\n{relay}\n{caller}");
        roundtrip(&source);
        compile(&mut library, &source).unwrap();
        assert_eq!(kvkind::body(&library.get_one("/lib/relay/.src")), relay.as_bytes());
        for (column, nickname) in [(-1, "p"), (1, "q")] {
            let parameter = library.get_one(&format!("/lib/relay/.param/@[2]int32:0,{column}"));
            let parameter = kvkind::def_param_full(&parameter).unwrap();
            assert_eq!(parameter.name, nickname);
            assert_eq!(parameter.pointer_type(), "*/lib/Point/");
            let operand = library.get_one(&format!("/lib/relay/.text/@[2]int32:1,{column}"));
            assert_eq!(kvkind::slot_text(kvkind::body(&operand)), format!("*[0,{column}]\0/lib/Point/"));
        }
        for (valid, invalid) in [
            ("*Point/ #p", "*Point #p"), ("data/:Point/", "data/:Point"),
            ("relay(data/)", "relay(data)"), ("target/:Point/", "target:Point/"),
            ("*p/)", "*p)"), ("*p/)", "p/)"), ("*q/ =", "*q ="),
            ("(*p)/x", "(*p)/x/"), ("(*p)/x", "(*p/)/x"),
        ] {
            let changed = source.replace(valid, invalid);
            assert!(compile(&mut library, &changed).is_err(), "{changed}");
            assert_eq!(kvkind::body(&library.get_one("/lib/relay/.src")), relay.as_bytes());
        }
    }

    #[test]
    fn map_member_names_follow_the_value_type() {
        let source = "def read(*'int64'int64 #m) -> (*int64 #x) { *x = (*m)/1 }
def test() -> () {
    data/:'int64'int64 = {}
    key:int64 = 1
    data/{key} = 8
    result:int64 = read(data/)
    println(result,data/1,data/{key})
}";
        roundtrip(source);
        for (valid, invalid) in [
            ("read(data/)", "read(data)"), ("read(data/)", "unknown(data)"),
            ("data/1", "data/1/"), ("data/{key}", "data/{key}/"),
            ("(*m)/1", "(*m)/1/"), ("println(result,", "println(result/,"),
        ] {
            assert!(vet(&source.replace(valid, invalid)).is_err(), "{invalid}");
        }
    }

    #[test]
    fn group_and_scalar_names_are_distinct() {
        for (source, expected) in [
            ("def f() -> () { m:'int64'int64 = {} }", "m/"),
            ("lib a/ { names:'[]char/utf8'int64 = {} }", "names/"),
            ("lib a/ { /data:'[int64]'int64 = {} }", "/data/"),
            ("def f() -> () { obj:map = read() }", "obj/"),
            ("def f() -> () { point:Point/ = {} }", "point/"),
            ("def f() -> () { point:(pkg/Point/) = read() }", "point/"),
            ("def f() -> () { m:('int64'int64) = read() }", "m/"),
            ("def f() -> () { m/:'bad'int64 = read() }", "无效"),
            ("def f() -> () { p/:/ = read() }", "无效"),
            ("def f() -> () { p:int64|Point/ = read() }", "不能混用"),
            ("def f() -> () { p/:Point/|int64 = read() }", "不能混用"),
            ("def f() -> () { point:/lib/shape/Point/ }", "point/"),
            ("def A/ { point:Point/ }", "point/"),
            ("def A/ { entries:'int64'int64={} }", "entries/"),
            ("def A/ { next/:*A/=None }", "不能以 / 结尾"),
            ("def f() -> () { value/:int64 = 1 }", "不能以 / 结尾"),
            ("def f() -> () { array/:[2]int64 = [1,2] }", "不能以 / 结尾"),
        ] {
            let error = vet(source).unwrap_err();
            assert!(error.contains(expected), "{source}: {error}");
            assert!(format(source).is_err());
        }
    }

    #[test]
    fn structure_names_are_qualified_and_exclusive() {
        let local = "def Point/ { x:int64=0 }";
        let nested = "lib p/ { def Point/ { x:int8=0 } }";
        for definitions in [format!("{local}\n{nested}"), format!("{nested}\n{local}")] {
            let source = format!("{definitions}\ndef f() -> () {{ point/:Point/ = {{x=500}} }}");
            vet(&source).unwrap();
            assert!(vet(&source.replace("point/:Point/", "point/:p/Point/")).is_err());
        }
        let (_store, mut library) = test_library("definition-collisions");
        compile(&mut library, "def p/Point/ { data/:'int64'int64={} }").unwrap();
        let original = library.get_one("/lib/p/Point/data/");
        assert!(!original.is_empty());
        let listing = printlib(&mut library, "/lib/p/Point");
        assert!(listing.contains("def p/Point/"), "{listing}");
        assert!(listing.contains("/lib/p/Point/data/ 'int64'int64"), "{listing}");
        for conflict in [
            "def p/Point() -> () {}",
            "def p/Point/child() -> () {}",
            "def f() -> () { p/Point/data() }",
            "def f() -> () { p/Point() }",
        ] {
            assert!(compile(&mut library, conflict).is_err(), "{conflict}");
            assert_eq!(library.get_one("/lib/p/Point/data/"), original);
        }
        compile(&mut library, "def q/Point() -> () {}").unwrap();
        assert!(compile(&mut library, "def q/Point/ {}").is_err());
        assert!(compile(&mut library, "def q/ {}").is_err());
        assert!(!library.get_one("/lib/q/Point/.text/@[2]int32:0,0").is_empty());
    }

    #[test]
    fn nested_groups_encode_each_map_key_by_its_own_type() {
        let (_store, mut library) = test_library("nested-group-path");
        let source = "def Box/ { counts/:'int64'int64={} }
def lookup(*'int64'Box/ #table) -> (*int64 #result) {
    *result = (*table)/1/counts/2
}";
        compile(&mut library, source).unwrap();
        let wire = library.get_one("/lib/lookup/.text/@[2]int32:1,-1");
        assert_eq!(kvkind::slot_text(kvkind::body(&wire)), "*[0,-1]/@int64:1/counts/@int64:2\0int64");
        for path in ["1/missing/2", "1/counts/other"] {
            assert!(vet(&source.replace("1/counts/2", path)).is_err(), "{path}");
        }
        assert!(vet("def Box/ { x:int64 }\ndef f() -> () { p/:Box/ = {}\n p/missing = 7 }").is_err());
    }

    #[test]
    fn array_writes_keep_the_shape_of_the_destination() {
        let (_store, mut library) = test_library("destination-array-shapes");
        register(&mut library, "def ndarray/_copy([+]float64) -> ([+]float64)");
        compile(&mut library, r#"
def copy(*[+]float64 #source) -> (*[+]float64 #array) { *array = ndarray/_copy(*source) }
def vector(*[]float64 #source) -> (*[]float64 #array) { *array = ndarray/_copy(*source) }
def fixed(*[4]float64 #source) -> (*[4]float64 #array) { *array = ndarray/_copy(*source) }
def matrix(*[2,4]float64 #source) -> (*[2,4]float64 #array) { *array = ndarray/_copy(*source) }
def Weights/ { hidden_weight:[4,2]float64; bias:[4]float64 }
def Layer/ { weights/:Weights/={} }
"#).unwrap();
        for (name, source, row, expected) in [
            ("load", "def load(*[+]float64 #source) -> (*Weights/ #weights) { (*weights)/hidden_weight = copy(*source) }", 1, "[4,2]float64"),
            ("nested", "def nested(*[+]float64 #source) -> (*Layer/ #layer) { (*layer)/weights/hidden_weight = copy(*source) }", 1, "[4,2]float64"),
            ("member", "def member(*[+]float64 #source) -> (*'int64'[4,2]float64 #arrays) { (*arrays)/1 = copy(*source) }", 1, "[4,2]float64"),
            ("dynamic", "def dynamic(*[+]float64 #source) -> (*'int64'[4,2]float64 #arrays) { index:int64 = 1\n (*arrays)/{index} = copy(*source) }", 3, "[4,2]float64"),
            ("bias", "def bias(*[]float64 #source) -> (*Weights/ #weights) { (*weights)/bias = vector(*source) }", 1, "[4]float64"),
            ("parameter", "def parameter(*[+]float64 #source) -> (*[4,2]float64 #array) { *array = copy(*source) }", 1, "[4,2]float64"),
            ("local", "def local(*[+]float64 #source) -> () { array:[4,2]float64 = []\n array = copy(*source) }", 2, "[4,2]float64"),
            ("reverse", "def reverse(*[4]float64 #source) -> (*[]float64 #target) { *target = fixed(*source) }", 1, "[4]float64"),
            ("declared", "def declared(*[4]float64 #source) -> () { output:[]float64 = fixed(*source) }", 1, "[4]float64"),
        ] {
            compile(&mut library, source).unwrap();
            let path = format!("/lib/{name}/.text/@[2]int32:{row},1");
            let slot = kvkind::slot_text(kvkind::body(&library.get_one(&path)));
            assert_eq!(slot.split_once('\0').unwrap().1, expected, "{path}");
            let mut visits = 0;
            let mut check = |line, column, cell: Cell<'_>| {
                if line == row && column == 1 {
                    let Cell::Slot(key, kind, _) = cell else { panic!("expected a write slot") };
                    assert_eq!(format!("{key}\0{kind}"), slot);
                    visits += 1;
                }
                Ok(())
            };
            visit_source(&library, name, source, &mut check).unwrap();
            visit_function(&library, name, &mut check).unwrap();
            assert_eq!(visits, 2);
        }
        for source in [
            "def mismatch(*[2,4]float64 #source) -> (*Weights/ #weights) { (*weights)/hidden_weight = matrix(*source) }",
            "def mismatch(*[]float64 #source) -> (*Weights/ #weights) { (*weights)/hidden_weight = vector(*source) }",
            "def mismatch(*[4]float64 #source) -> (*[]int64 #target) { *target = fixed(*source) }",
        ] {
            let error = compile(&mut library, source).unwrap_err();
            assert!(error.contains("cannot write"), "{error}");
        }
    }

    #[test]
    fn source_uses_the_published_function_path() {
        let (_store, mut library) = test_library("source-function-path");
        compile(&mut library, "def Point/ { x:int64=0 }").unwrap();
        for (package, name) in [("geometry", "Point"), ("geometry", "plane/Point")] {
            let function = format!("def {name}(*Point/ #input) -> (*int64 #result) {{ *result = (*input)/x }}");
            compile(&mut library, &format!("lib {package}/ {{ {function} }}")).unwrap();
            let path = format!("{package}/{name}");
            let stored = library.get_one(&format!("/lib/{path}/.src"));
            let source = std::str::from_utf8(kvkind::body(&stored)).unwrap();
            assert_eq!(source, function);
            visit_source(&library, &path, source, |_, _, _| Ok(())).unwrap();
            visit_function(&library, &path, |_, _, _| Ok(())).unwrap();
            assert!(visit_source(&library, &format!("other{name}"), source, |_, _, _| Ok(())).is_err());
        }
    }

    #[test]
    fn visit_function_checks_both_tables_before_emitting() {
        let (_store, mut library) = test_library("source-function-tables");
        let source = "def scale(*int64 #value) -> (*int64 #out) { *out = *value × 2 }";
        let name = "model/scale";
        let program = format!("lib model/ {{ {source} }}");
        for path in [".param/@[2]int32:0,1", ".text/@[2]int32:1,-1"] {
            compile(&mut library, &program).unwrap();
            visit_function(&library, name, |_, _, _| Ok(())).unwrap();
            let checked = checked_function(&library, name).unwrap();
            assert!(checked.sig.returns[0].effect.unwrap().requires_write());
            library.del(&format!("/lib/{name}/{path}")).unwrap();
            assert!(checked_function(&library, name).is_err());
            let error = visit_function(&library, name, |_, _, _| panic!("emitted inconsistent function")).unwrap_err();
            assert!(error.contains(".src does not match"), "{error}");
            visit_source(&library, name, source, |_, _, _| Ok(())).unwrap();
        }
    }

    #[test]
    fn checked_function_preserves_shader_control_flow_and_requires_its_target() {
        let (_store, mut library) = test_library("shader-source");
        compile(&mut library, "def sample(*float32 #input) -> (*float32 #result) on gpu {
            sum:float32 = 0.0
            index:int64 = 0
            while (index < 32) { sum = sum + *input; index = index + 1 }
            *result = sum
        }").unwrap();
        let shader = checked_function(&library, "sample").unwrap();
        assert!(matches!(&shader.body[2], Stmt::While(_)));
        assert_eq!(shader.architecture, "gpu");
        library.del("/lib/sample/.target").unwrap();
        assert!(matches!(checked_function(&library, "sample"), Err(error) if error.contains(".target")));
    }

    #[test]
    fn source_reuses_inferred_path_scopes() {
        let (_store, mut library) = test_library("source-path-scope");
        register(&mut library, "def kvspace/_listlen([]char/utf32) -> (int64)");
        let count = "def count(*[]char/utf32 #prefix) -> (*int64 #out) { *out = kvspace/_listlen(*prefix) }";
        let relay = "def relay(*[]char/utf32 #root) -> (*int64 #out) { *out = count(*root) }";
        compile(&mut library, &format!("{count}\n{relay}")).unwrap();
        for (name, source) in [("count", count), ("relay", relay)] {
            let bytes = library.get_one(&format!("/lib/{name}/.param/@[2]int32:0,-1"));
            let parameter = kvkind::def_param_full(&bytes).unwrap();
            assert!(parameter.scope == ast::PathScope::Key);
            let mut visited = false;
            visit_source(&library, name, source, |row, column, cell| {
                if let (0, -1, Cell::Slot(nickname, _, flags)) = (row, column, cell) {
                    assert_eq!(nickname, parameter.name);
                    assert_eq!(flags, kvkind::parameter_flags(&parameter));
                    visited = true;
                }
                Ok(())
            }).unwrap();
            assert!(visited);
        }
    }

    #[test]
    fn structure_fields_match_across_source_files() {
        let (_store, mut library) = test_library("structure-fields");
        let definition = "def p/Box/ { score:int64=0; active:bool=false; next:*p/Box/=None }";
        let function = "def transfer(*Record/ #input) -> (*Record/ #output) { (*output)/box/score = (*input)/box/score }";
        compile(&mut library, definition).unwrap();
        let typed = "def f(*(p/Box/) #input) -> (*bool #output) { *output = (*input)/score }";
        assert!(compile(&mut library, typed).unwrap_err().contains("cannot assign int64 to bool"));
        compile(&mut library, "def Record/ { box/:p/Box/={} }").unwrap();
        compile(&mut library, function).unwrap();
        let mut fields = Vec::new();
        visit_source(&library, "transfer", function, |row, column, cell| {
            if row == 0 { return Ok(()) }
            if let Cell::Slot(name, ty, _) = cell {
                let wire = library.get_one(&format!("/lib/transfer/.text/@[2]int32:{row},{column}"));
                assert_eq!(kvkind::write_slot_name(&wire), (name.to_owned(), ty.to_owned()));
                fields.push((name.to_owned(), ty.to_owned()));
            }
            Ok(())
        }).unwrap();
        assert_eq!(fields, [("*[0,-1]/box/score".into(), "int64".into()), ("*[0,1]/box/score".into(), "int64".into())]);
        let invalid = "def read(*'int64'p/Box/ #input) -> (*bool #result) { *result = (*input)/1/score }";
        assert!(vet_with_store(&mut library, invalid).unwrap_err().contains("cannot assign int64 to bool"));
        let original = "def make() -> () { box/:p/Box/ = {score=4 active=true} }";
        compile(&mut library, original).unwrap();
        for invalid in ["unknown=5", "score=2.5", "active=1"] {
            let source = original.replace("score=4 active=true", invalid);
            assert!(vet(&format!("{definition}\n{source}")).is_err());
            assert!(compile(&mut library, &source).is_err());
            assert_eq!(kvkind::body(&library.get_one("/lib/make/.src")), original.as_bytes());
        }
    }

    #[test]
    fn invalid_group_cannot_replace_a_published_definition() {
        let (_store, mut library) = test_library("group-publication");
        let source = "def f() -> () { m/:'int64'int64 = {}\n m/1 = 3 }";
        compile(&mut library, &format!("def p/Point/ {{ x:int64=7 }}\n{source}")).unwrap();
        let original = library.get_one("/lib/p/Point/x");
        assert_eq!(kvkind::body(&original), &7i64.to_le_bytes());
        for invalid in ["def p/Point { x:int64=1 }", "def p/Point/ { x:int64=1 }\ndef f() -> () { m:'int64'int64 = {} }"] {
            assert!(compile(&mut library, invalid).is_err());
            assert_eq!(library.get_one("/lib/p/Point/x"), original);
            assert_eq!(kvkind::body(&library.get_one("/lib/f/.src")), source.as_bytes());
        }
    }

    #[test]
    fn member_subscript_preserves_the_element_across_instructions() {
        let (_store, mut library) = test_library("member-subscript-types");
        compile(&mut library, "def Weights/ { output_weight:[1,4]float64; counts:[]int64 }\ndef Layer/ { weights/:Weights/={} }").unwrap();
        for (name, group, member, kind) in [
            ("scale", "Weights", "output_weight[0,column]", "float64"),
            ("nested", "Layer", "weights/output_weight[0,column]", "float64"),
            ("count", "Weights", "counts[column]", "int64"),
        ] {
            let source = format!("def {name}(*{group}/ #weights, *{kind} #factor) -> (*{kind} #out) {{\n column:int64 = 2\n *out = *factor × (*weights)/{member}\n}}");
            compile(&mut library, &source).unwrap();
            let text = |row, column| {
                let path = format!("/lib/{name}/.text/@[2]int32:{row},{column}");
                kvkind::slot_text(kvkind::body(&library.get_one(&path)))
            };
            let temporary = text(2, 1);
            assert_eq!(temporary.split_once('\0').map(|(_, ty)| ty), Some(kind), "{source}: {temporary:?}");
            assert_eq!(text(3, -2), temporary);
            let mut visits = 0;
            let mut check = |row, column, cell: Cell<'_>| {
                if matches!((row, column), (2, 1) | (3, -2)) {
                    let Cell::Slot(key, ty, _) = cell else { panic!("expected an array element") };
                    assert_eq!(format!("{key}\0{ty}"), temporary);
                    visits += 1;
                }
                Ok(())
            };
            visit_source(&library, name, &source, &mut check).unwrap();
            visit_function(&library, name, &mut check).unwrap();
            assert_eq!(visits, 4);
        }
        for invalid in [
            "def bad(*Weights/ #weights) -> (*int64 #out) { *out = (*weights)/output_weight[0,1] }",
            "def bad(*Weights/ #weights, *int64 #factor) -> (*int64 #out) { *out = *factor × (*weights)/output_weight[0,1] }",
        ] {
            assert!(compile(&mut library, invalid).is_err(), "{invalid}");
        }
    }

    #[test]
    fn member_arguments_bind_the_field_without_a_copy() {
        let (_store, mut library) = test_library("field-bindings");
        register(&mut library, "def ndarray/_at([+]int64, int64) -> (int64)");
        register(&mut library, "def string/_len([]char/utf32) -> (int64)");
        compile(&mut library, r#"def Record/ { samples:[3]int64=[3,7,8]; name:[]char/utf32="杭州" }
            def inspect(*Record/ #data) -> (*int64 #item, *int64 #length) {
                *item = ndarray/_at((*data)/samples, 1)
                *length = string/_len((*data)/name)
            }"#).unwrap();
        for (row, field) in [(1, "samples\0[3]int64"), (2, "name\0[]char/utf32")] {
            let wire = library.get_one(&format!("/lib/inspect/.text/@[2]int32:{row},-1"));
            assert_eq!(kvkind::slot_text(kvkind::body(&wire)), format!("*[0,-1]/{field}"));
        }
    }

    #[test]
    fn structure_array_fields_can_bind_a_runtime_length() {
        let (_store, mut library) = test_library("array-field-length");
        compile(&mut library, "def Request/ { draws:[]float64; flags:[]bool }").unwrap();
        for (field, kind) in [("draws", "[]float64"), ("flags", "[]bool")] {
            let key = format!("/lib/Request/{field}");
            assert_eq!(library.langtype_of(&key), kind);
            assert!(kvkind::body(&library.get_one(&key)).is_empty());
        }
        for kind in ["[]int128", "[]map", "[][]float64", "[0]float64"] {
            assert!(compile(&mut library, &format!("def Invalid/ {{ value:{kind} }}")).is_err(), "{kind}");
        }
    }

    #[test]
    fn structure_prototypes_materialize_nested_defaults_in_dependency_order() {
        let (_store, mut library) = test_library("nested-prototypes");
        let source = "def Group/ { entry/:Entry/={}; entry:int64=42 }
                      def Entry/ { point/:geometry/Point/={} }
                      def geometry/Point/ { x:int64=13; next:*Group/=None }";
        compile(&mut library, source).unwrap();
        assert_eq!(library.langtype_of("/lib/Group/"), kvkind::KIND_DEF_STRUCT);
        assert_eq!(library.langtype_of("/lib/Group/entry/"), "/lib/Entry/");
        assert_eq!(library.langtype_of("/lib/Group/entry/point/"), "/lib/geometry/Point/");
        assert_eq!(library.langtype_of("/lib/Group/entry/point/next"), "*/lib/Group/");
        assert_eq!(kvkind::body(&library.get_one("/lib/Group/entry")), &42i64.to_le_bytes());
        let original = library.get_one("/lib/Group/entry/point/x");
        assert_eq!(kvkind::body(&original), &13i64.to_le_bytes());
        for invalid in [
            "def Group/ { item/:Group/={} }",
            "def Group/ { item/:Entry/={} }\ndef Entry/ { item/:Group/={} }",
            "def geometry/Point/ { group/:Group/={} }",
        ] {
            assert!(compile(&mut library, invalid).unwrap_err().contains("循环包含"));
            assert_eq!(library.get_one("/lib/Group/entry/point/x"), original);
            assert_eq!(library.get_one("/lib/geometry/Point/x"), original);
        }
    }

    #[test]
    fn structure_construction_checks_the_concrete_destination_before_publishing() {
        let (_store, mut library) = test_library("constructor-types");
        compile(&mut library, "def Point/ { x:int64=3 }\ndef Box/ { point/:Point/={} }
            def flag() -> (*bool #result) { *result = true }").unwrap();
        let source = "def make(*int64 #x) -> (*Box/ #out) { *out/ = Box/ {point/=Point/ {x=*x}} }";
        compile(&mut library, source).unwrap();
        let original = library.get_one("/lib/make/.text/@[2]int32:2,1");
        assert_eq!(kvkind::slot_text(kvkind::body(&original)), "*[0,1]/point/x\0int64");
        for invalid in [
            "Point/ {x=2}",
            "Box/ {point/=Box/ {}}",
            "Box/ {point/=Point/ {x=false}}",
            "Box/ {point/=Point/ {x=2 x=3}}",
            "Box/ {point/=Point/ {z=2}}",
            "{point/={x=flag()}}",
            "{point/={x=unknown}}",
            "{point/={x=unknown + 2}}",
            "{point/={x={}}}",
            "{point/={2 3}}",
            "{point={x=2}}",
        ] {
            let changed = source.replace("Box/ {point/=Point/ {x=*x}}", invalid);
            assert!(compile(&mut library, &changed).is_err(), "{changed}");
            assert_eq!(library.get_one("/lib/make/.text/@[2]int32:2,1"), original);
            assert_eq!(kvkind::body(&library.get_one("/lib/make/.src")), source.as_bytes());
        }
        let conflict = "def make() -> () { p/:Point/={}\np/:Box/ = struct/_new() }";
        assert!(compile(&mut library, conflict).unwrap_err().contains("不能改为"));
        let mismatch = source.replace("x=*x", "x=flag()");
        assert!(compile(&mut library, &mismatch).unwrap_err().contains("*out/point/x: TypeError"));
        assert_eq!(kvkind::body(&library.get_one("/lib/make/.src")), source.as_bytes());
    }

    #[test]
    fn struct_definition_uses_child_keys() {
        let (_store, mut kv) = test_library("struct");
        compile(
            &mut kv,
            "def Point/ {\n\tx:int64=3\n\tnext:*Point/=None\n}\n",
        )
        .unwrap();
        let proto = kv.get_one("/lib/Point/");
        assert_eq!(
            kvkind::kind(&proto, &kv.langtype_of("/lib/Point/")),
            "def struct"
        );
        assert!(kvkind::body(&proto).is_empty());
        assert_eq!(kv.langtype_of("/lib/Point/x"), "int64");
        assert_eq!(kvkind::body(&kv.get_one("/lib/Point/x")), &3i64.to_le_bytes());
        assert_eq!(kv.langtype_of("/lib/Point/next"), "*/lib/Point/");
        assert!(kvkind::body(&kv.get_one("/lib/Point/next")).is_empty());
    }

    #[test]
    fn dot_is_ordinary_char_contiguous_coords() {
        let (_store, mut kv) = test_library("dot");
        register(&mut kv, "def _foo.bar([]char/utf32) -> (int64)");
        register(&mut kv, "def _baz([]char/utf32) -> (int64)");
        compile(
            &mut kv,
            "lib t/ {\ndef main() -> () {\ny:int64 = _foo.bar(\"x\")\nw:int64 = _baz(\"z\")\n}\n}\n",
        )
        .unwrap();
        assert_eq!(
            kvkind::kind(
                &kv.get_one("/lib/t/main/.text/@[2]int32:0,0"),
                &kv.langtype_of("/lib/t/main/.text/@[2]int32:0,0")
            ),
            "rwfunc"
        );
        assert!(
            kvkind::value_string(&kv.get_one("/lib/t/main/.text/@[2]int32:1,0")).contains("foo.bar"),
            "'.' 应作普通字符保留在 opcode 内（单一 token foo.bar）"
        );
        assert!(
            !kv.get_one("/lib/t/main/.text/@[2]int32:2,0").is_empty(),
            "[2,0] 应有指令：坐标不得空缺"
        );
        assert!(
            kvkind::value_string(&kv.get_one("/lib/t/main/.text/@[2]int32:3,0")).contains("return"),
            "[3,0] 应为 terminate 追加的 return（连续无空缺）"
        );
        assert!(
            kv.get_one("/lib/t/main/.text/@[2]int32:4,0").is_empty(),
            "[4,0] 应为帧末尾（连续无空缺）"
        );
    }

    #[test]
    fn fallthrough_into_label_is_error() {
        let mut seq = Vec::new();
        let mut labels = HashMap::new();
        let r = collect_insts(
            vec![
                Stmt::Instruction(Instruction {
                    expr: Some(crate::ast::leaf("1")),
                    writes: vec!["x".into()],
                    ..Default::default()
                }),
                Stmt::Scope(crate::ast::ScopeStmt {
                    comments: Vec::new(),
                    label: "_open".into(),
                    synthetic: false,
                    body: vec![Stmt::Instruction(Instruction {
                        expr: Some(crate::ast::leaf("return")),
                        ..Default::default()
                    })],
                }),
            ],
            &mut seq,
            &mut labels,
        );
        assert!(r.unwrap_err().contains("falls through into block label"));
    }

    #[test]
    fn named_block_falls_through_without_return() {
        let (_store, mut kv) = test_library("named_block");
        compile(
            &mut kv,
            "lib t/ {\ndef main() -> () {\nx:int64 = 1\ninner: {\nx = 2\n}\nx = 3\n}\n}\n",
        )
        .unwrap();
        let mut returns = Vec::new();
        let mut last_opcode = String::new();
        let mut ordinal = 1;
        loop {
            let key = format!("/lib/t/main/.text/@[2]int32:{ordinal},0");
            let value = kv.get_one(&key);
            if value.is_empty() {
                break;
            }
            let opcode = kvkind::value_string(&value);
            if opcode.contains("return") {
                returns.push(ordinal);
            }
            last_opcode = opcode;
            ordinal += 1;
        }
        assert!(last_opcode.contains("return"), "函数级隐式 return 必须保留");
        assert_eq!(
            returns.len(),
            1,
            "具名块不应额外产生 return；实际 return 出现在 irseq {returns:?}"
        );
    }

    #[test]
    fn unterminated_block_is_error() {
        let mut seq = Vec::new();
        let mut labels = HashMap::new();
        let r = collect_insts(
            vec![Stmt::Scope(crate::ast::ScopeStmt {
                comments: Vec::new(),
                label: "_open".into(),
                synthetic: true,
                body: vec![Stmt::Instruction(Instruction {
                    expr: Some(crate::ast::leaf("1")),
                    writes: vec!["x".into()],
                    ..Default::default()
                })],
            })],
            &mut seq,
            &mut labels,
        );
        assert!(r.unwrap_err().contains("does not end with return/goto/br"));
    }
}
