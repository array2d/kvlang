use std::fmt;

use super::scanner::Pos;
use super::symbol;


#[derive(Clone)]
pub enum Stmt {
    Instruction(Instruction),
    If(IfStmt),
    For(ForStmt),
    While(WhileStmt),
    Break(BreakStmt),
    Continue(ContinueStmt),
    Scope(ScopeStmt),
}

impl fmt::Display for Stmt {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Stmt::Instruction(s) => write!(f, "{s}"),
            Stmt::If(s) => write!(f, "{s}"),
            Stmt::For(s) => write!(f, "{s}"),
            Stmt::While(s) => write!(f, "{s}"),
            Stmt::Break(s) => write!(f, "{s}"),
            Stmt::Continue(s) => write!(f, "{s}"),
            Stmt::Scope(s) => write!(f, "{s}"),
        }
    }
}

impl Stmt {
    pub fn first_line(&self) -> String {
        match self {
            Stmt::Instruction(s) => s.to_string(),
            Stmt::If(_) => "if".to_string(),
            Stmt::For(_) => "for".to_string(),
            Stmt::While(_) => "while".to_string(),
            Stmt::Break(_) => "break".to_string(),
            Stmt::Continue(_) => "continue".to_string(),
            Stmt::Scope(s) => s.label.clone(),
        }
    }
}

pub fn stmt_comments(st: &Stmt) -> &[String] {
    match st {
        Stmt::Instruction(s) => &s.comments,
        Stmt::If(s) => &s.comments,
        Stmt::For(s) => &s.comments,
        Stmt::While(s) => &s.comments,
        Stmt::Break(s) => &s.comments,
        Stmt::Continue(s) => &s.comments,
        Stmt::Scope(s) => &s.comments,
    }
}


#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
#[repr(u8)]
pub enum PathScope {
    Value,
    Key,
    Children,
    Tree,
}

impl PathScope {
    pub fn suffix(self) -> &'static str {
        match self {
            Self::Value | Self::Key => "",
            Self::Children => "/*",
            Self::Tree => "/**",
        }
    }
}

#[derive(Clone)]
pub struct Param {
    pub scope: PathScope,
    pub name: String,
    pub ty: String,
    pub by_ref: String,
    pub effect: Option<crate::effects::Effect>,
    pub optional: bool,
}

impl Param {
    pub fn reads_output(&self) -> bool {
        self.effect.is_some_and(|effect| effect.reads() && effect.writes())
    }

    pub fn fixed_path(&self) -> Option<&str> {
        self.name.starts_with('/').then_some(&self.name)
    }

    pub fn pointer_type(&self) -> String {
        format!("{}{}", self.by_ref, self.ty)
    }

    pub fn declared_type(&self) -> String {
        let ty = self.ty.strip_suffix("...").unwrap_or(&self.ty);
        format!("{}{ty}", self.by_ref)
    }

    pub fn value_type(&self) -> String {
        let ty = self.ty.strip_suffix("...").unwrap_or(&self.ty);
        let prefix = self.by_ref.strip_prefix(['*', '@']).unwrap_or(&self.by_ref);
        format!("{prefix}{ty}")
    }
}

#[derive(Clone)]
pub struct FuncSig {
    pub name: String,
    pub params: Vec<Param>,
    pub returns: Vec<Param>,
}

pub(crate) fn param_decl(p: &Param) -> String {
    let mut sb = String::new();
    if p.optional {
        sb.push_str("optional ");
    }
    if let Some(effect) = p.effect {
        sb.push_str(effect.marker());
        sb.push(' ');
    }
    if let Some(path) = p.fixed_path() {
        if p.ty != "index" {
            sb.push_str(&p.ty);
            sb.push(' ');
        }
        sb.push_str(path);
        return sb;
    }
    sb.push_str(&p.by_ref);
    sb.push_str(&p.ty);
    if !p.name.is_empty() {
        if !p.by_ref.is_empty() || !p.ty.is_empty() {
            sb.push(' ');
        }
        sb.push('#');
        sb.push_str(&p.name);
        sb.push_str(p.scope.suffix());
    }
    sb
}

impl FuncSig {
    pub(crate) fn readable_output(&self) -> Option<usize> {
        self.returns.iter().position(Param::reads_output)
    }

    pub(crate) fn check_bit_writes(&self) -> Result<(), &'static str> {
        if self.name == "_copy" {
            let value = |parameter: &Param| parameter.ty == "[]bit" && parameter.by_ref.is_empty()
                && !parameter.optional && !parameter.reads_output();
            if !matches!((&self.params[..], &self.returns[..]), ([input], [output]) if value(input) && value(output)) {
                return Err("expected def _copy(R []bit #value) -> (W []bit #result)");
            }
        } else if self.returns.iter().any(|parameter|
            parameter.ty.split('|').any(|kind| super::langtype::bit_width(kind).is_some()))
        {
            return Err("只有同型复制 _copy 允许使用 []bit 写参");
        }
        Ok(())
    }

    pub fn sig_string(&self, prefix: &str) -> String {
        let mut sb = String::new();
        sb.push_str(prefix);
        sb.push(' ');
        sb.push_str(&self.name);
        sb.push('(');
        for (i, p) in self.params.iter().enumerate() {
            if i > 0 {
                sb.push_str(", ");
            }
            sb.push_str(&param_decl(p));
        }
        sb.push_str(") -> (");
        for (i, p) in self.returns.iter().enumerate() {
            if i > 0 {
                sb.push_str(", ");
            }
            sb.push_str(&param_decl(p));
        }
        sb.push(')');
        sb
    }

    pub fn langtype_list(&self) -> Vec<String> {
        self.params
            .iter()
            .chain(self.returns.iter())
            .map(Param::value_type)
            .collect()
    }

    pub fn dynamic(&self) -> bool {
        self.params.last().is_some_and(|p| p.ty.ends_with("..."))
    }

    pub fn num_reads(&self) -> i32 {
        self.params.len() as i32
    }

    pub fn num_writes(&self) -> i32 {
        self.returns.len() as i32
    }
}

impl fmt::Display for FuncSig {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.sig_string("def"))
    }
}


#[derive(Clone)]
pub struct Func {
    pub architecture: String,
    pub declaration: Option<(Pos, Pos)>,
    pub comments: Vec<String>,
    pub sig: FuncSig,
    pub body: Vec<Stmt>,
    pub pkg: String,
}

impl Func {
    fn definition(&self) -> String {
        format!("{}{}", self.sig, architecture_suffix(&self.architecture))
    }

    pub fn full_text(&self) -> String {
        let mut sb = String::new();
        for c in &self.comments {
            sb.push_str(c);
            sb.push('\n');
        }
        sb.push_str(&self.definition());
        sb.push_str(" {\n");
        for st in &self.body {
            for c in stmt_comments(st) {
                sb.push_str("    ");
                sb.push_str(c);
                sb.push('\n');
            }
            sb.push_str("    ");
            sb.push_str(&st.to_string());
            sb.push('\n');
        }
        sb.push('}');
        sb
    }
}

pub const RWKERNEL_LANGUAGES: [&str; 3] = ["c", "cuda", "rust"];
pub(crate) const DEFAULT_ARCHITECTURE: &str = "cpu";

pub(crate) fn architecture_suffix(architecture: &str) -> String {
    match architecture {
        DEFAULT_ARCHITECTURE => String::new(),
        _ => format!(" on {architecture}"),
    }
}

pub struct RwkernelDecl {
    pub architecture: String,
    pub sig: FuncSig,
}

#[derive(Clone)]
pub struct TypeDecl {
    pub comments: Vec<String>,
    pub name: String,
    pub parent: String,
    pub pkg: String,
}

impl TypeDecl {
    pub fn qualified_name(&self) -> String {
        super::keytree::qualified_name(&self.pkg, &self.name)
    }
}

#[derive(Clone)]
pub struct Field {
    pub name: String,
    pub ty: String,
    pub default: Option<Expr>,
    pub body: std::sync::Arc<[u8]>,
}

#[derive(Clone)]
pub struct StructDecl {
    pub comments: Vec<String>,
    pub name: String,
    pub pkg: String,
    pub fields: Vec<Field>,
}

fn typed_name(name: &str, ty: &str) -> String {
    format!("{name}:{ty}")
}

impl StructDecl {
    pub fn sig_string(&self) -> String {
        let mut sb = format!("def {} {{", self.name);
        for (i, fld) in self.fields.iter().enumerate() {
            sb.push_str(if i > 0 { "; " } else { " " });
            sb.push_str(&typed_name(&fld.name, &fld.ty));
            if let Some(default) = &fld.default {
                sb.push('=');
                sb.push_str(&default.to_string());
            }
        }
        sb.push_str(" }");
        sb
    }
}


#[derive(Clone, Copy, PartialEq, Eq)]
pub enum LitKind {
    LitNone,
    LitInt,
    LitFloat,
    LitString,
    LitRawString,
    LitBool,
    LitNil,
}

impl fmt::Display for LitKind {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let s = match self {
            LitKind::LitNone => "none",
            LitKind::LitInt => "int",
            LitKind::LitFloat => "float",
            LitKind::LitString => "string",
            LitKind::LitRawString => "rawstring",
            LitKind::LitBool => "bool",
            LitKind::LitNil => "nil",
        };
        write!(f, "{s}")
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum CallKind {
    Syntax,
    Rwfunc,
    Rwkernel,
}

#[derive(Clone)]
pub struct Expr {
    pub named_members: bool,
    pub call_kind: CallKind,
    pub op: String,
    pub args: Vec<Expr>,
    pub val: String,
    pub quote: u8,
    pub lit: LitKind,
}

pub const DEREF_OP: &str = "*";

pub const MEMBER_READ_OP: &str = "=";
pub const ABSOLUTE_STACK_KEY_OP: &str = "vthread/abskey";
pub const SET_LANGTYPE_OP: &str = "xvalue/setlangtype";

impl Expr {
    pub fn call_name(&self) -> String {
        match self.call_kind {
            CallKind::Rwfunc => self.op.strip_prefix("/lib/").unwrap_or(&self.op).to_owned(),
            CallKind::Rwkernel => symbol::rwkernel_instruction_prefixed_name(&self.op),
            CallKind::Syntax => symbol::rwkernel_instruction_prefixed_name(&symbol::semantic_rwkernel_name(&self.op)),
        }
    }

    pub fn explicit_call(&self) -> bool {
        self.call_kind != CallKind::Syntax || matches!(self.op.as_str(), ABSOLUTE_STACK_KEY_OP | SET_LANGTYPE_OP)
    }

    pub fn is_leaf(&self) -> bool {
        self.op.is_empty()
    }

    pub fn integer_constant(&self) -> Option<&str> {
        match self.args.as_slice() {
            [number] if number.lit == LitKind::LitInt && self.call_kind == CallKind::Syntax
                && super::builtin::is_int_kind(&self.op) => Some(&number.val),
            _ => None,
        }
    }

    pub fn is_array_literal(&self) -> bool {
        matches!(self.op.as_str(), "[]" | "[...]")
    }

    pub fn is_group_literal(&self) -> bool {
        self.call_kind == CallKind::Syntax && matches!(self.op.as_str(), "map/new" | "struct/new")
    }

    pub fn is_struct_literal(&self) -> bool {
        self.call_kind == CallKind::Syntax && self.op == "struct/new"
    }
}

pub fn leaf(v: &str) -> Expr {
    Expr {
        named_members: false,
        call_kind: CallKind::Syntax,
        op: String::new(),
        args: Vec::new(),
        val: v.to_string(),
        quote: 0,
        lit: if matches!(v, "true" | "false") { LitKind::LitBool } else { LitKind::LitNone },
    }
}

pub fn str_lit(v: &str) -> Expr {
    Expr {
        named_members: false,
        call_kind: CallKind::Syntax,
        op: String::new(),
        args: Vec::new(),
        val: v.to_string(),
        quote: b'"',
        lit: LitKind::LitString,
    }
}

pub fn raw_str(v: &str) -> Expr {
    Expr {
        named_members: false,
        call_kind: CallKind::Syntax,
        op: String::new(),
        args: Vec::new(),
        val: v.to_string(),
        quote: b'"',
        lit: LitKind::LitRawString,
    }
}

pub fn int_lit(v: &str) -> Expr {
    Expr {
        named_members: false,
        call_kind: CallKind::Syntax,
        op: String::new(),
        args: Vec::new(),
        val: v.to_string(),
        quote: 0,
        lit: LitKind::LitInt,
    }
}

pub fn float_lit(v: &str) -> Expr {
    Expr {
        named_members: false,
        call_kind: CallKind::Syntax,
        op: String::new(),
        args: Vec::new(),
        val: v.to_string(),
        quote: 0,
        lit: LitKind::LitFloat,
    }
}

pub fn call(op: &str, args: Vec<Expr>) -> Expr {
    Expr {
        named_members: false,
        call_kind: CallKind::Syntax,
        op: op.to_string(),
        args,
        val: String::new(),
        quote: 0,
        lit: LitKind::LitNone,
    }
}

impl Expr {
    pub fn infix_prec(op: &str) -> i32 {
        symbol::lookup(op).precedence
    }

    pub(crate) fn member_path(&self) -> String {
        let mut path = self.args[0].to_string().trim_end_matches('/').to_owned();
        if path.starts_with('*') {
            path = format!("({path})");
        }
        for member in &self.args[1..] {
            path.push('/');
            path.push_str(&member.val);
        }
        path
    }

    fn string_prec(&self, outer_prec: i32) -> String {
        if self.is_leaf() {
            if self.quote != 0 {
                if self.lit == LitKind::LitRawString {
                    return raw_string_lit(&self.val);
                }
                return format!("\"{}\"", escape_string(&self.val));
            }
            return self.val.clone();
        }
        if self.op == MEMBER_READ_OP && self.args.len() >= 2 {
            let base = &self.args[0];
            let bare_base = base.is_leaf()
                || base.op == MEMBER_READ_OP
                || (symbol::lookup(&base.op).precedence == 0
                    && !is_operator_char(base.op.as_bytes()[0]));
            let mut s = if bare_base {
                base.string_prec(200).trim_end_matches('/').to_string()
            } else {
                format!("({})", base.string_prec(0))
            };
            for seg in &self.args[1..] {
                s.push('/');
                s.push_str(&member_seg_text(seg));
            }
            return s;
        }
        if self.call_kind == CallKind::Syntax && self.op == "ndarray/at" {
            return subscript(&self.args[0].string_prec(200), &self.args[1..]);
        }
        if self.call_kind == CallKind::Syntax && self.op == "map/new" {
            return group_literal(&self.args, self.named_members);
        }
        if self.is_struct_literal() {
            let prototype = self.args[0].val.trim_start_matches("/lib/");
            let fields = group_literal(&self.args[1..], true);
            return format!("{prototype} {fields}");
        }
        let operator = symbol::lookup(&self.op);
        if operator.precedence > 0 && self.args.len() == 2 {
            let left = self.args[0].string_prec(operator.precedence);
            let right = self.args[1].string_prec(operator.precedence + 1);
            let s = format!("{left} {} {right}", self.op);
            if outer_prec > operator.precedence {
                return format!("({s})");
            }
            return s;
        }
        if operator.unary && self.args.len() == 1 {
            return format!("{}{}", self.op, self.args[0].string_prec(200));
        }
        let args: Vec<String> = self.args.iter().map(|a| a.to_string()).collect();
        if self.is_array_literal() {
            let suffix = if self.op == "[...]" { "..." } else { "" };
            return format!("[{}{suffix}]", args.join(", "));
        }
        let name = if self.call_kind == CallKind::Syntax && self.op.contains('/') && !self.op.starts_with("char/") {
            self.call_name()
        } else {
            self.op.clone()
        };
        format!("{name}({})", args.join(", "))
    }
}

fn group_literal(values: &[Expr], named: bool) -> String {
    if values.is_empty() {
        return "{}".into();
    }
    let items: Vec<_> = if named {
        values.chunks_exact(2).map(|pair| format!("{}={}", pair[0].val, pair[1])).collect()
    } else {
        values.iter().map(ToString::to_string).collect()
    };
    format!("{{ {} }}", items.join(", "))
}

impl fmt::Display for Expr {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.string_prec(0))
    }
}


#[derive(Clone, Copy, Default, PartialEq)]
pub enum WriteBinding {
    #[default]
    Implicit,
    Assignment,
    Arrow,
}

#[derive(Clone, Default)]
pub struct Instruction {
    pub binding: WriteBinding,
    pub comments: Vec<String>,
    pub expr: Option<Expr>,
    pub writes: Vec<String>,
    pub write_types: Vec<String>,
    pub operand_kind: String,
    pub pos: Pos,
}

impl Instruction {
    pub fn changes_langtype(&self) -> bool {
        self.expr.as_ref().is_some_and(|expression| expression.call_kind == CallKind::Syntax && expression.op == SET_LANGTYPE_OP)
    }

    pub fn flat(&self) -> (String, Vec<String>) {
        let e = match &self.expr {
            Some(e) => e,
            None => return (String::new(), Vec::new()),
        };
        if e.is_leaf() {
            let v = &e.val;
            if v == "return" {
                return ("return".to_string(), Vec::new());
            }
            if e.quote != 0 {
                return ("=".to_string(), vec![format!("\"{v}")]);
            }
            return ("=".to_string(), vec![v.clone()]);
        }
        if e.op == DEREF_OP {
            match e.args.first() {
                Some(a) if a.is_leaf() => return ("=".to_string(), vec![format!("*{}", a.val)]),
                _ => {
                    return (
                        DEREF_OP.to_string(),
                        e.args.iter().map(|a| a.to_string()).collect(),
                    )
                }
            }
        }
        if e.op == MEMBER_READ_OP && e.args.len() >= 2 {
            return ("=".to_string(), vec![e.member_path()]);
        }
        let opcode = e.op.clone();
        let reads: Vec<String> = e
            .args
            .iter()
            .map(|a| {
                if a.quote != 0 {
                    format!("\"{}", a.val)
                } else {
                    a.integer_constant().unwrap_or(&a.val).to_owned()
                }
            })
            .collect();
        (opcode, reads)
    }

    fn join_typed_writes(&self) -> String {
        let mut names = self.writes.iter().enumerate().map(|(index, key)| {
            let name = write_name(key);
            match self.write_types.get(index) {
                Some(kind) if name != "_" && !kind.is_empty() => typed_name(&name, kind),
                _ => name,
            }
        });
        match self.writes.len() {
            1 if self.binding != WriteBinding::Arrow => names.next().unwrap(),
            _ => format!("({})", names.collect::<Vec<_>>().join(", ")),
        }
    }
}

fn subscript(base: &str, indices: &[Expr]) -> String {
    let coordinates = indices.iter().map(Expr::to_string).collect::<Vec<_>>().join(", ");
    if base.starts_with('*') { format!("({base})[{coordinates}]") } else { format!("{base}[{coordinates}]") }
}

impl fmt::Display for Instruction {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let Some(value) = &self.expr else { return Ok(()) };
        if self.writes.is_empty() {
            return value.fmt(f);
        }
        let writes = self.join_typed_writes();
        if self.binding == WriteBinding::Arrow {
            return write!(f, "{value} -> {writes}");
        }
        if value.call_kind == CallKind::Syntax && value.op == "ndarray/set" {
            let (element, indices) = value.args.split_last().unwrap();
            return write!(f, "{} = {element}", subscript(&writes, indices));
        }
        write!(f, "{writes} = {value}")
    }
}


#[derive(Clone)]
pub struct IfStmt {
    pub comments: Vec<String>,
    pub cond: Option<Instruction>,
    pub then_: Vec<Stmt>,
    pub else_: Vec<Stmt>,
}

impl fmt::Display for IfStmt {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let cond = self
            .cond
            .as_ref()
            .map(|c| c.to_string())
            .unwrap_or_default();
        let mut r = format!("if ({cond}) {{\n");
        for st in &self.then_ {
            r.push_str(&format!("\t{st}\n"));
        }
        r.push('}');
        if !self.else_.is_empty() {
            r.push_str(" else {\n");
            for st in &self.else_ {
                r.push_str(&format!("\t{st}\n"));
            }
            r.push('}');
        }
        write!(f, "{r}")
    }
}

#[derive(Clone)]
pub struct ForStmt {
    pub pos: Pos,
    pub comments: Vec<String>,
    pub var: String,
    pub iter: Expr,
    pub body: Vec<Stmt>,
}

impl fmt::Display for ForStmt {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let mut r = format!("for ({} in {}) {{\n", self.var, self.iter);
        for st in &self.body {
            r.push_str(&format!("\t{st}\n"));
        }
        write!(f, "{r}}}")
    }
}

#[derive(Clone)]
pub struct WhileStmt {
    pub comments: Vec<String>,
    pub cond: Option<Instruction>,
    pub body: Vec<Stmt>,
}

impl fmt::Display for WhileStmt {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let cond = self
            .cond
            .as_ref()
            .map(|c| c.to_string())
            .unwrap_or_default();
        let mut r = format!("while ({cond}) {{\n");
        for st in &self.body {
            r.push_str(&format!("\t{st}\n"));
        }
        write!(f, "{r}}}")
    }
}

#[derive(Clone)]
pub struct BreakStmt {
    pub comments: Vec<String>,
}

impl fmt::Display for BreakStmt {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "break")
    }
}

#[derive(Clone)]
pub struct ContinueStmt {
    pub comments: Vec<String>,
}

impl fmt::Display for ContinueStmt {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "continue")
    }
}

#[derive(Clone)]
pub struct ScopeStmt {
    pub comments: Vec<String>,
    pub label: String,
    pub body: Vec<Stmt>,
    pub synthetic: bool,
}

impl fmt::Display for ScopeStmt {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let mut r = format!("{}: {{\n", self.label);
        for st in &self.body {
            r.push_str(&format!("\t{st}\n"));
        }
        write!(f, "{r}}}")
    }
}


#[derive(Clone, Default)]
pub struct File {
    pub types: Vec<TypeDecl>,
    pub structs: Vec<StructDecl>,
    pub funcs: Vec<Func>,
    pub top_level_calls: Vec<Instruction>,
    pub init_body: Vec<Stmt>,
}

#[derive(Default)]
struct PkgNode {
    types: Vec<TypeDecl>,
    structs: Vec<StructDecl>,
    funcs: Vec<Func>,
    body: Vec<Stmt>,
    children: std::collections::BTreeMap<String, PkgNode>,
}

fn pkg_node<'a>(root: &'a mut PkgNode, pkg: &str) -> &'a mut PkgNode {
    if pkg.is_empty() {
        return root;
    }
    let mut cur = root;
    for seg in pkg.split('/') {
        cur = cur.children.entry(seg.to_string()).or_default();
    }
    cur
}

pub(crate) fn write_library_header(output: &mut String, indent: &str, name: &str) {
    output.push_str(indent);
    output.push_str("lib ");
    output.push_str(name);
    output.push_str("/ {\n");
}

fn emit_node(sb: &mut String, node: &PkgNode, indent: &str) {
    let mut items: Vec<String> = Vec::new();
    for declaration in &node.types {
        let mut item = String::new();
        for comment in &declaration.comments {
            item.push_str(indent);
            item.push_str(comment);
            item.push('\n');
        }
        item.push_str(&format!("{indent}def {} {}", declaration.name, declaration.parent));
        items.push(item);
    }
    for d in &node.structs {
        let mut s = String::new();
        for c in &d.comments {
            s.push_str(indent);
            s.push_str(c);
            s.push('\n');
        }
        s.push_str(indent);
        s.push_str(&d.sig_string());
        items.push(s);
    }
    for f in &node.funcs {
        let mut s = String::new();
        for c in &f.comments {
            s.push_str(indent);
            s.push_str(c);
            s.push('\n');
        }
        s.push_str(indent);
        s.push_str(&f.definition());
        s.push_str(" {\n");
        format_body(&mut s, &f.body, &format!("{indent}\t"));
        s.push_str(indent);
        s.push('}');
        items.push(s);
    }
    if !node.body.is_empty() {
        let mut s = String::new();
        format_body(&mut s, &node.body, indent);
        items.push(s.trim_end_matches('\n').to_string());
    }
    for (name, child) in &node.children {
        let mut s = String::new();
        write_library_header(&mut s, indent, name);
        emit_node(&mut s, child, &format!("{indent}\t"));
        s.push('\n');
        s.push_str(indent);
        s.push('}');
        items.push(s);
    }
    sb.push_str(&items.join("\n\n"));
}

impl File {
    pub fn format(&self) -> String {
        let mut root = PkgNode::default();
        for declaration in &self.types {
            pkg_node(&mut root, &declaration.pkg).types.push(declaration.clone());
        }
        for d in &self.structs {
            pkg_node(&mut root, &d.pkg).structs.push(d.clone());
        }
        for f in &self.funcs {
            let n = pkg_node(&mut root, &f.pkg);
            if f.declaration.is_none() {
                n.body.extend(f.body.clone());
            } else {
                n.funcs.push(f.clone());
            }
        }
        let mut sb = String::new();
        emit_node(&mut sb, &root, "");
        for inst in &self.top_level_calls {
            if !sb.is_empty() {
                sb.push('\n');
            }
            for c in &inst.comments {
                sb.push_str(c);
                sb.push('\n');
            }
            sb.push_str(&inst.to_string());
        }
        sb
    }
}

fn format_body(sb: &mut String, stmts: &[Stmt], indent: &str) {
    for (i, st) in stmts.iter().enumerate() {
        if i > 0 {
            let prev = &stmts[i - 1];
            let prev_block = matches!(prev, Stmt::Scope(_) | Stmt::If(_));
            let cur_block = matches!(st, Stmt::Scope(_) | Stmt::If(_));
            if prev_block || cur_block {
                sb.push('\n');
            }
        }
        for c in stmt_comments(st) {
            sb.push_str(indent);
            sb.push_str(c);
            sb.push('\n');
        }
        let child = format!("{indent}\t");
        match st {
            Stmt::Instruction(s) => {
                sb.push_str(indent);
                sb.push_str(&s.to_string());
                sb.push('\n');
            }
            Stmt::Scope(s) => {
                sb.push_str(indent);
                sb.push_str(&s.label);
                sb.push_str(": {\n");
                format_body(sb, &s.body, &child);
                sb.push_str(indent);
                sb.push_str("}\n");
            }
            Stmt::If(s) => {
                let cond = s.cond.as_ref().map(|c| c.to_string()).unwrap_or_default();
                sb.push_str(indent);
                sb.push_str(&format!("if ({cond}) {{\n"));
                format_body(sb, &s.then_, &child);
                if !s.else_.is_empty() {
                    sb.push_str(indent);
                    sb.push_str("} else {\n");
                    format_body(sb, &s.else_, &child);
                }
                sb.push_str(indent);
                sb.push_str("}\n");
            }
            Stmt::For(s) => {
                sb.push_str(indent);
                sb.push_str(&format!("for ({} in {}) {{\n", s.var, s.iter));
                format_body(sb, &s.body, &child);
                sb.push_str(indent);
                sb.push_str("}\n");
            }
            Stmt::While(s) => {
                let cond = s.cond.as_ref().map(|c| c.to_string()).unwrap_or_default();
                sb.push_str(indent);
                sb.push_str(&format!("while ({cond}) {{\n"));
                format_body(sb, &s.body, &child);
                sb.push_str(indent);
                sb.push_str("}\n");
            }
            Stmt::Break(_) => {
                sb.push_str(indent);
                sb.push_str("break\n");
            }
            Stmt::Continue(_) => {
                sb.push_str(indent);
                sb.push_str("continue\n");
            }
        }
    }
}


pub(crate) fn escape_string(s: &str) -> String {
    let mut b = String::new();
    for c in s.chars() {
        match c {
            '\\' => b.push_str("\\\\"),
            '"' => b.push_str("\\\""),
            '\0' => b.push_str("\\0"),
            '\n' => b.push_str("\\n"),
            '\t' => b.push_str("\\t"),
            '\r' => b.push_str("\\r"),
            '\x0b' => b.push_str("\\v"),
            '\x0c' => b.push_str("\\f"),
            c => b.push(c),
        }
    }
    b
}

fn raw_string_lit(v: &str) -> String {
    let bytes = v.as_bytes();
    let mut n = 0usize;
    let mut k = 0;
    while k < bytes.len() {
        if bytes[k] == b'"' {
            let mut h = 0;
            let mut j = k + 1;
            while j < bytes.len() && bytes[j] == b'#' {
                h += 1;
                j += 1;
            }
            if h + 1 > n {
                n = h + 1;
            }
        }
        k += 1;
    }
    let hashes = "#".repeat(n);
    format!("r{hashes}\"{v}\"{hashes}")
}

fn is_operator_char(c: u8) -> bool {
    symbol::scanner_one_char_ops().contains(&c)
}

fn write_name(path: &str) -> String {
    let Some((base, suffix)) = path.split_once('/').filter(|(base, _)| !base.is_empty()) else {
        return path.to_owned();
    };
    let mut name = base.to_owned();
    for segment in suffix.split('/') {
        name.push('/');
        if segment.is_empty() || segment.starts_with('{') || is_bare_member_key(segment) {
            name.push_str(segment);
        } else {
            name.push('"');
            name.push_str(&escape_string(segment));
            name.push('"');
        }
    }
    name
}

fn member_seg_text(seg: &Expr) -> String {
    if !seg.is_leaf() {
        return format!("{{{seg}}}");
    }
    if let Some(name) = seg.val.strip_suffix('/') {
        return format!("{}/", member_seg_text(&Expr { val: name.to_owned(), ..seg.clone() }));
    }
    if seg.quote == 0 {
        if matches!(seg.lit, LitKind::LitInt | LitKind::LitFloat) {
            return seg.val.clone();
        }
        return format!("{{{}}}", seg.val);
    }
    let v = seg.val.as_str();
    if seg.lit != LitKind::LitRawString && is_bare_member_key(v) {
        return v.to_string();
    }
    format!("\"{}\"", escape_string(v))
}

fn is_bare_member_key(v: &str) -> bool {
    let b = v.as_bytes();
    let Some(&c0) = b.first() else {
        return false;
    };
    let digits = b.strip_prefix(b"-").unwrap_or(b);
    if !digits.is_empty() && digits.iter().all(u8::is_ascii_digit) {
        return true;
    }
    if c0 == b'[' {
        return v.ends_with(']')
            && v[1..v.len() - 1]
                .bytes()
                .all(|c| c.is_ascii_digit() || matches!(c, b',' | b'.' | b'-'));
    }
    let ident_start = c0.is_ascii_alphabetic() || c0 == b'_' || c0 >= 0x80;
    ident_start
        && !super::scanner::has_token_delim(v)
        && !v.contains(['"', '\'', '.'])
        && !symbol::unicode_ops()
            .iter()
            .any(|op| v.contains(op.as_str()))
        && !matches!(
            v,
            "return" | "if" | "else" | "for" | "while" | "break" | "continue"
        )
}
