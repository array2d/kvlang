
use super::ast::{
    self, Expr, Field, Func, FuncSig, Instruction, Param, RwkernelDecl, Stmt, StructDecl,
    MEMBER_READ_OP,
};
use super::keytree;
use super::scanner::{scan_with_diags, Diagnostic, Kind, Pos, Token};
use super::symbol;

pub fn has_errors(diags: &[Diagnostic]) -> bool {
    diags.iter().any(|d| !d.warn && !d.info)
}

pub fn parse_code(src: &str) -> Result<(ast::File, Vec<Diagnostic>), String> {
    if src.trim().is_empty() {
        return Err("empty input".to_string());
    }
    let lines: Vec<String> = src.split('\n').map(|s| s.to_string()).collect();
    let (tokens, lex_errors) = scan_with_diags(src);
    let mut p = Parser {
        tokens,
        pos: 0,
        errors: lex_errors,
        ptr_params: Vec::new(),
        value_params: Vec::new(),
        flow: FlowCtx::default(),
    };
    let f = p.parse_file();
    for d in &mut p.errors {
        if d.pos.line > 0 && (d.pos.line as usize) <= lines.len() {
            d.source = lines[(d.pos.line - 1) as usize].clone();
        }
        d.src_name = "<inline>".to_string();
    }
    Ok((f, p.errors))
}


#[derive(Clone, Copy, PartialEq, Eq)]
enum SignatureSite {
    Rwfunc,
    RwDeclaration,
}

struct Parser {
    tokens: Vec<Token>,
    pos: usize,
    errors: Vec<Diagnostic>,
    ptr_params: Vec<String>,
    value_params: Vec<String>,
    flow: FlowCtx,
}

#[derive(Default)]
struct FlowCtx {
    loop_depth: u32,
    labels: Vec<(String, Pos)>,
    jumps: Vec<(Expr, Pos)>,
}

fn canonical_write_slot_text(text: &str) -> String {
    let mut current = text.trim();
    loop {
        if current.len() < 2 || !current.starts_with('(') || !current.ends_with(')') {
            break;
        }
        let inner = current[1..current.len() - 1].trim();
        let mut depth = 0i32;
        let mut paired = true;
        for byte in inner.bytes() {
            match byte {
                b'(' => depth += 1,
                b')' => {
                    depth -= 1;
                    if depth < 0 {
                        paired = false;
                        break;
                    }
                }
                _ => {}
            }
        }
        if !paired || depth != 0 || inner.is_empty() {
            break;
        }
        current = inner;
    }
    let Some(name) = current.strip_prefix('*') else {
        return text.to_string();
    };
    let mut characters = name.chars();
    let Some(first) = characters.next() else {
        return text.to_string();
    };
    let identifier_start = first == '_' || first.is_alphabetic();
    let identifier_rest = characters.all(|c| c == '_' || c.is_alphanumeric());
    if identifier_start && identifier_rest {
        current.to_string()
    } else {
        text.to_string()
    }
}

impl Parser {
    fn error_at(&mut self, pos: Pos, message: String) {
        self.errors.push(Diagnostic {
            pos,
            message,
            warn: false,
            info: false,
            source: String::new(),
            src_file: String::new(),
            src_name: String::new(),
        });
    }

    fn parse_list_item(&mut self, items: &mut Vec<Expr>, ctx: &str) {
        let before = self.pos;
        if let Some(e) = self.parse_pratt(0) {
            items.push(e);
        }
        if self.pos == before {
            let t = self.advance();
            self.error_at(
                t.pos,
                format!("unexpected {} {:?} in {ctx}", t.kind, t.value),
            );
        }
    }

    fn finish_flow(&mut self, outer: FlowCtx) {
        let flow = std::mem::replace(&mut self.flow, outer);
        let mut defined: std::collections::HashMap<String, Pos> = std::collections::HashMap::new();
        for (label, pos) in flow.labels {
            if let Some(first) = defined.get(&label) {
                let msg = format!(
                    "duplicate block label {label:?} (first defined at {}:{})",
                    first.line, first.col
                );
                self.error_at(pos, msg);
            } else {
                defined.insert(label, pos);
            }
        }
        for (e, pos) in flow.jumps {
            let (want, label_args): (usize, &[usize]) = if e.op.trim_start_matches("/lib/") == "_goto" {
                (1, &[0])
            } else {
                (3, &[1, 2])
            };
            if e.args.len() != want {
                let shape = if want == 1 {
                    "_goto(label)"
                } else {
                    "_branch(cond, then_label, else_label)"
                };
                self.error_at(
                    pos,
                    format!(
                        "{} expects {want} argument(s) — {shape}; got {}",
                        e.op,
                        e.args.len()
                    ),
                );
                continue;
            }
            for &i in label_args {
                let a = &e.args[i];
                if !a.is_leaf() || a.quote != 0 || !defined.contains_key(&a.val) {
                    let shown = if a.is_leaf() {
                        a.val.clone()
                    } else {
                        a.to_string()
                    };
                    self.error_at(
                        pos,
                        format!(
                            "{}: unknown label {shown:?} — target must be a block label `name: {{ … }}` defined in this function",
                            e.op
                        ),
                    );
                }
            }
        }
    }

    fn peek(&self) -> Token {
        self.tokens
            .get(self.pos)
            .cloned()
            .unwrap_or_else(|| Token::eof(Pos { line: 0, col: 0 }))
    }

    fn peek_at(&self, offset: isize) -> Token {
        let idx = self.pos as isize + offset;
        if idx < 0 || idx >= self.tokens.len() as isize {
            return Token::eof(Pos { line: 0, col: 0 });
        }
        self.tokens[idx as usize].clone()
    }

    fn advance(&mut self) -> Token {
        let t = self.peek();
        if self.pos < self.tokens.len() {
            self.pos += 1;
        }
        t
    }

    fn eat(&mut self, k: Kind) -> bool {
        if self.peek().kind == k {
            self.advance();
            true
        } else {
            false
        }
    }

    fn expect(&mut self, k: Kind) -> Token {
        let t = self.advance();
        if t.kind != k {
            self.errors.push(Diagnostic {
                pos: t.pos,
                message: format!("expected {k}, got {} {:?}", t.kind, t.value),
                warn: false,
                info: false,
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
            return Token {
                kind: k,
                value: String::new(),
                pos: t.pos,
                quote: 0,
            };
        }
        t
    }

    fn skip_newlines(&mut self) {
        while self.peek().kind == Kind::Newline {
            self.advance();
        }
    }

    fn next_statement_token(&self, mut offset: isize) -> Token {
        loop {
            let token = self.peek_at(offset);
            match token.kind {
                Kind::Newline | Kind::Comment => offset += 1,
                _ => return token,
            }
        }
    }

    fn skip_newlines_and_comments(&mut self) {
        loop {
            let k = self.peek().kind;
            if k == Kind::Newline || k == Kind::Comment {
                self.advance();
            } else {
                break;
            }
        }
    }

    fn collect_leading_comments(&mut self) -> Vec<String> {
        let mut comments = Vec::new();
        loop {
            match self.peek().kind {
                Kind::Newline => {
                    self.advance();
                }
                Kind::Comment => comments.push(self.advance().value),
                _ => return comments,
            }
        }
    }


    fn parse_file(&mut self) -> ast::File {
        let mut f = ast::File::default();
        loop {
            let comments = self.collect_leading_comments();
            if self.peek().kind == Kind::EOF {
                break;
            }

            let is_lib = self.peek().kind == Kind::Ident
                && self.peek().value == "lib"
                && self.peek_at(1).kind == Kind::Ident;
            if is_lib {
                self.parse_lib_body(&mut f, "");
                continue;
            }

            let is_struct = self.peek().kind == Kind::Ident
                && self.peek().value == "struct"
                && self.peek_at(1).kind == Kind::Ident
                && self.peek_at(2).kind == Kind::LBrace;
            if is_struct {
                let mut decl = self.parse_struct_decl();
                decl.comments = comments;
                f.structs.push(decl);
                continue;
            }

            if self.peek().kind == Kind::Ident && self.peek().value == "rwkernel" {
                let decl = self.parse_rwkernel_decl();
                f.rwkernel_decls.push(decl);
            } else if self.peek().kind == Kind::Ident && self.peek().value == "rwfunc" {
                if f.package.is_empty() {
                    let pos = self.peek().pos;
                    self.errors.push(Diagnostic {
                        pos,
                        message: "rwfunc outside lib block — registering under /lib/<name>; consider wrapping in 'lib pkgname { }'".to_string(),
                        info: true,
                        warn: false,
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                }
                let mut func = self.parse_func();
                func.comments = comments;
                f.funcs.push(func);
            } else if matches!(self.peek().kind, Kind::If | Kind::While | Kind::For) {
                let t = self.peek();
                let lower = t.kind.to_str().to_lowercase();
                self.errors.push(Diagnostic {
                    pos: t.pos,
                    message: format!("top-level {lower} is not supported — wrap in main()"),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
                self.advance();
            } else {
                let prev_pos = self.pos;
                let insts = self.parse_inst();
                if !insts.is_empty() {
                    for (k, mut inst) in insts.into_iter().enumerate() {
                        if inst.expr.is_some() {
                            if k == 0 {
                                inst.comments = comments.clone();
                            }
                            f.top_level_calls.push(inst);
                        }
                    }
                } else if self.pos == prev_pos {
                    if self.peek().kind != Kind::EOF {
                        let t = self.peek();
                        self.errors.push(Diagnostic {
                            pos: t.pos,
                            message: format!(
                                "unexpected token {} {:?} at top level",
                                t.kind, t.value
                            ),
                            warn: false,
                            info: false,
                            source: String::new(),
                            src_file: String::new(),
                            src_name: String::new(),
                        });
                        self.advance();
                    }
                }
            }
        }
        self.finish_flow(FlowCtx::default());
        f
    }

    fn qualified_name(&mut self) -> String {
        let mut name = self.advance().value;
        while self.eat(Kind::PathSeparator) {
            name.push('/');
            name.push_str(&self.expect(Kind::Ident).value);
        }
        name
    }

    fn parse_lib_body(&mut self, f: &mut ast::File, prefix: &str) {
        self.advance();
        let name = self.qualified_name();
        let pkg = if prefix.is_empty() {
            name.clone()
        } else {
            format!("{prefix}/{name}")
        };
        if name == "lib" && prefix.is_empty() {
            let pos = self.peek().pos;
            self.errors.push(Diagnostic {
                pos,
                message: format!(
                    "package name {name:?} expands to /lib/lib/ — consider a different name"
                ),
                info: true,
                warn: false,
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
        }
        let prev_pkg = f.package.clone();
        f.package = pkg.clone();
        self.expect(Kind::LBrace);
        let outer_flow = std::mem::take(&mut self.flow);
        let mut body: Vec<Stmt> = Vec::new();
        loop {
            let mut comments = self.collect_leading_comments();
            if self.peek().kind == Kind::RBrace || self.peek().kind == Kind::EOF {
                break;
            }
            let is_nested_lib = self.peek().kind == Kind::Ident
                && self.peek().value == "lib"
                && self.peek_at(1).kind == Kind::Ident;
            if is_nested_lib {
                self.parse_lib_body(f, &pkg);
                continue;
            }
            let is_struct = self.peek().kind == Kind::Ident
                && self.peek().value == "struct"
                && self.peek_at(1).kind == Kind::Ident
                && self.peek_at(2).kind == Kind::LBrace;
            if is_struct {
                let mut decl = self.parse_struct_decl();
                decl.pkg = pkg.clone();
                decl.comments = comments;
                f.structs.push(decl);
                continue;
            }
            if self.peek().kind == Kind::Ident && self.peek().value == "rwkernel" {
                let mut decl = self.parse_rwkernel_decl();
                decl.pkg = pkg.clone();
                decl.comments = comments;
                f.rwkernel_decls.push(decl);
                continue;
            } else if self.peek().kind == Kind::Ident && self.peek().value == "rwfunc" {
                let mut func = self.parse_func();
                func.pkg = pkg.clone();
                func.comments = comments;
                f.funcs.push(func);
                continue;
            }
            let sts = self.parse_stmt();
            if sts.is_empty() {
                break;
            }
            for st in sts {
                let cs = std::mem::take(&mut comments);
                body.push(attach_comments(st, cs));
            }
        }
        self.expect(Kind::RBrace);
        self.finish_flow(outer_flow);
        if !body.is_empty() {
            f.funcs.push(Func {
                declaration: None,
                comments: Vec::new(),
                sig: FuncSig {
                    name: "init".to_string(),
                    params: Vec::new(),
                    returns: Vec::new(),
                },
                body,
                pkg: pkg.clone(),
            });
        }
        f.package = prev_pkg;
    }

    fn parse_func(&mut self) -> Func {
        let start = self.peek().pos;
        let sig = self.parse_func_sig();
        self.check_param_types(&sig, SignatureSite::Rwfunc);
        self.check_variadic(&sig);
        self.check_param_dup(&sig);
        self.ptr_params = sig
            .params
            .iter()
            .chain(sig.returns.iter())
            .filter(|p| !p.by_ref.is_empty() || p.ty.starts_with('/') || super::kvkind::is_map_langtype(&p.ty))
            .map(|p| p.name.clone())
            .collect();
        self.value_params = sig
            .params
            .iter()
            .filter(|p| p.by_ref.is_empty())
            .map(|p| p.name.clone())
            .collect();
        self.skip_newlines_and_comments();
        self.expect(Kind::LBrace);
        let outer_flow = std::mem::take(&mut self.flow);
        let body = self.parse_body();
        let end = self.expect(Kind::RBrace).pos;
        self.finish_flow(outer_flow);
        self.ptr_params.clear();
        self.value_params.clear();
        Func {
            declaration: Some((start, end)),
            comments: Vec::new(),
            sig,
            body,
            pkg: String::new(),
        }
    }

    fn parse_rwkernel_decl(&mut self) -> RwkernelDecl {
        let declaration_position = self.advance().pos;
        let mut decl = RwkernelDecl {
            comments: Vec::new(),
            sig: FuncSig {
                name: String::new(),
                params: Vec::new(),
                returns: Vec::new(),
            },
            pkg: String::new(),
        };
        if self.peek().kind == Kind::Ident {
            decl.sig.name = self.qualified_name();
        }
        if self.peek().kind == Kind::LParen {
            self.advance();
            decl.sig.params = self.parse_param_list_side(Kind::RParen, true);
            self.expect(Kind::RParen);
        }
        if self.peek().kind == Kind::Arrow {
            self.advance();
            self.skip_newlines();
            if self.peek().kind == Kind::LParen {
                self.advance();
                decl.sig.returns = self.parse_param_list_side(Kind::RParen, false);
                self.expect(Kind::RParen);
            }
        }
        let next = self.next_statement_token(0);
        if next.kind == Kind::LBrace {
            self.error_at(next.pos, format!("rwkernel {} 只能声明签名，不能有 kvlang 函数体", decl.sig.name));
            self.skip_newlines_and_comments();
            self.advance();
            self.parse_body();
            self.expect(Kind::RBrace);
        }
        if !symbol::rwkernel_instruction_has_prefix(&decl.sig.name) {
            self.error_at(declaration_position, format!("rwkernel {}: instruction name must start with _", decl.sig.name));
        }
        if decl.sig.params.iter().chain(&decl.sig.returns).any(|p| p.scope != ast::PathScope::Value) {
            self.error_at(declaration_position, "子路径范围只用于 rwfunc 参数".to_string());
        }
        self.check_param_types(&decl.sig, SignatureSite::RwDeclaration);
        self.check_variadic(&decl.sig);
        self.check_param_dup(&decl.sig);
        decl
    }

    fn parse_struct_decl(&mut self) -> StructDecl {
        self.advance();
        let name = self.advance().value;
        self.expect(Kind::LBrace);
        let mut fields = Vec::new();
        loop {
            while matches!(
                self.peek().kind,
                Kind::Newline | Kind::Comma | Kind::Comment
            ) {
                self.advance();
            }
            if self.peek().kind == Kind::RBrace || self.peek().kind == Kind::EOF {
                break;
            }
            if self.peek().kind != Kind::Ident {
                let t = self.peek();
                self.errors.push(Diagnostic {
                    pos: t.pos,
                    message: format!("struct {name:?}: expected field name, got {:?}", t.value),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
                break;
            }
            let fname = self.advance().value;
            let mut ty = String::new();
            if self.peek().kind == Kind::Colon {
                self.advance();
                ty = self.parse_type();
                if ty.is_empty() {
                    self.errors.push(Diagnostic {
                        pos: Pos { line: 0, col: 0 },
                        message: format!(
                            "struct field {fname:?}: empty kindexp is only allowed in                              signature slots (`name:`)"
                        ),
                        warn: false,
                        info: false,
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                }
            }
            let mut default = None;
            if self.peek().kind == Kind::Arrow && self.peek().value == "=" {
                self.advance();
                let pos = self.peek().pos;
                default = self.parse_pratt(0);
                if default.as_ref().is_some_and(expr_is_scalar_lit)
                    && !super::langtype::is_plain_kind(&ty)
                {
                    self.push_unknown_type("struct field", &fname, &ty, pos);
                }
                if let Some(d) = &default {
                    for mut diag in super::lower::check_field_default(&fname, &ty, d) {
                        diag.pos = pos;
                        self.errors.push(diag);
                    }
                }
            }
            fields.push(Field {
                name: fname,
                ty,
                default,
            });
        }
        self.expect(Kind::RBrace);
        StructDecl {
            comments: Vec::new(),
            name,
            pkg: String::new(),
            fields,
        }
    }

    fn parse_func_sig(&mut self) -> FuncSig {
        let declaration_position = self.advance().pos;
        let mut sig = FuncSig {
            name: String::new(),
            params: Vec::new(),
            returns: Vec::new(),
        };
        if self.peek().kind == Kind::Ident {
            sig.name = self.advance().value;
        }
        if symbol::rwkernel_instruction_has_prefix(&sig.name) {
            self.error_at(declaration_position, format!("rwfunc {}: function name must not start with _", sig.name));
        }
        if self.peek().kind == Kind::LParen {
            self.advance();
            sig.params = self.parse_param_list_side(Kind::RParen, true);
            self.expect(Kind::RParen);
        }
        if self.peek().kind == Kind::Arrow {
            self.advance();
            self.skip_newlines();
            if self.peek().kind == Kind::LParen {
                self.advance();
                sig.returns = self.parse_param_list_side(Kind::RParen, false);
                self.expect(Kind::RParen);
            } else {
                sig.returns = self.parse_param_list_side(Kind::LBrace, false);
            }
        }
        sig
    }

    fn parse_type(&mut self) -> String {
        let raw = self.parse_type_raw();
        if type_has_any(&raw) {
            self.errors.push(Diagnostic {
                pos: Pos { line: 0, col: 0 },
                message: "unknown type \"any\" — `any` 不再是类型名；不约束请写空 kindexp：                          签名槽 `name:`、Ptr 目标 `*`、mapexpr value `[k]/`"
                    .to_string(),
                warn: false,
                info: false,
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
            return String::new();
        }
        super::langtype::expand_struct_refs(&raw)
    }

    fn parse_type_raw(&mut self) -> String {
        let mut sb = String::new();
        let mut depth = 0i32;
        loop {
            let t = self.peek();
            match t.kind {
                Kind::LBrack => {
                    depth += 1;
                    sb.push('[');
                    self.advance();
                }
                Kind::RBrack => {
                    depth -= 1;
                    sb.push(']');
                    self.advance();
                }
                Kind::LParen => {
                    depth += 1;
                    sb.push('(');
                    self.advance();
                }
                Kind::RParen if depth > 0 => {
                    depth -= 1;
                    sb.push(')');
                    self.advance();
                }
                Kind::Comment => return sb,
                Kind::Ident if t.value == "inplace" && depth == 0 && !sb.is_empty() => return sb,
                Kind::Ident | Kind::Literal if t.value.starts_with('#') => {
                    self.errors.push(Diagnostic {
                        pos: t.pos,
                        warn: false,
                        info: false,
                        message: format!(
                            "参数名不带 `$`：`{}` 已废除，写成 `#{}`",
                            t.value,
                            t.value.trim_start_matches('#')
                        ),
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                    self.advance();
                    return sb;
                }
                Kind::Literal if t.quote == b'\'' => {
                    sb.push('\'');
                    sb.push_str(&t.value);
                    sb.push('\'');
                    self.advance();
                }
                Kind::Ident | Kind::Literal => {
                    sb.push_str(&t.value);
                    self.advance();
                }
                Kind::Comma => {
                    if depth > 0 {
                        sb.push(',');
                        self.advance();
                    } else {
                        return sb;
                    }
                }
                Kind::PathSeparator => {
                    sb.push('/');
                    self.advance();
                }
                _ => return sb,
            }
        }
    }

    fn parse_param_list_side(&mut self, stop: Kind, is_read_side: bool) -> Vec<Param> {
        let mut params = Vec::new();
        while self.peek().kind != stop && self.peek().kind != Kind::EOF {
            self.skip_newlines();
            if self.peek().kind == stop {
                break;
            }
            if self.eat(Kind::Comma) {
                continue;
            }
            let mut inplace = false;
            let at = self.peek();
            if at.kind == Kind::Ident && at.value == "inplace" {
                self.advance();
                if is_read_side {
                    self.errors.push(Diagnostic {
                        pos: at.pos,
                        warn: false,
                        info: false,
                        message: "`inplace` 只能修饰 rwfunc 或 rwkernel 的写参；读参不得标记 \
                                  ——正确形态是写参列表里的 `inplace T #name`，读参直接写 `T #name`"
                            .to_string(),
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                } else {
                    inplace = true;
                }
            }
            if self.peek().kind == Kind::Comment {
                let t = self.peek().clone();
                let name = self.take_param_name(&t).unwrap_or_default();
                self.errors.push(Diagnostic {
                    pos: t.pos,
                    warn: false,
                    info: false,
                    message: format!(
                        "参数必须声明类型：`{name}` 的类型为空 —— 注释名 `#name` 只是名字，类型要写在前面的类型位置（`*int64 #{name}`）"
                    ),
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
                params.push(Param {
                    scope: ast::PathScope::Value,
                    name,
                    ty: String::new(),
                    by_ref: String::new(),
                    has_ty: false,
                    inplace,
                });
                continue;
            }
            let start = self.peek();
            if !matches!(start.kind, Kind::Ident | Kind::Literal | Kind::LBrack) {
                break;
            }
            if self.peek_at(1).kind == Kind::Colon {
                self.advance();
                self.advance();
                let ty = self.parse_type();
                self.errors.push(Diagnostic {
                    pos: start.pos,
                    warn: false,
                    info: false,
                    message: format!(
                        "参数声明必须是 `*T #name` 或 `T #name`；旧写法 `{}:{}` 不再接受",
                        start.value, ty
                    ),
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
                params.push(Param {
                    scope: ast::PathScope::Value,
                    name: start.value,
                    ty,
                    by_ref: String::new(),
                    has_ty: true,
                    inplace: false,
                });
                continue;
            }
            let ty = self.parse_type();
            let t = self.peek().clone();
            let name = match self.take_param_name(&t) {
                Some(n) => n,
                None => self.reject_param_name_junk(&t, &ty),
            };
            let by_ref = ty
                .chars()
                .take_while(|c| *c == '*' || *c == '@')
                .collect::<String>();
            let ty_value = ty.trim_start_matches(['*', '@']).to_string();
            if ty_value.is_empty() {
                self.errors.push(Diagnostic {
                    pos: t.pos,
                    warn: false,
                    info: false,
                    message: format!("参数必须声明类型：`{name}` 的类型为空"),
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
            let after = self.peek();
            if after.kind == Kind::Ident && after.value == "inplace" {
                self.advance();
                self.errors.push(Diagnostic {
                    pos: after.pos,
                    warn: false,
                    info: false,
                    message: format!(
                        "`inplace` 写在参数类型之前：`inplace {}`；写在名字之后不再接受",
                        ty.trim()
                    ),
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
            let (name, scope) = match name.split_once('/') {
                Some((base, "*")) if !base.is_empty() => (base.to_owned(), ast::PathScope::Children),
                Some((base, "**")) if !base.is_empty() => (base.to_owned(), ast::PathScope::Tree),
                Some(_) => {
                    self.error_at(t.pos, format!("参数名 {name} 只能以 /* 或 /** 声明子路径"));
                    (name, ast::PathScope::Value)
                }
                None => (name, ast::PathScope::Value),
            };
            if scope != ast::PathScope::Value && !super::lower::base_is_path_string(&ty_value) {
                self.error_at(t.pos, format!("子路径参数 {name} 需要字符路径类型"));
            }
            params.push(Param { scope, name, ty: ty_value, by_ref, has_ty: true, inplace });
        }
        params
    }

    fn take_param_name(&mut self, t: &Token) -> Option<String> {
        if t.kind != Kind::Comment {
            return None;
        }
        let name = t.value.strip_prefix('#')?;
        if name.is_empty() {
            return None;
        }
        self.advance();
        Some(name.to_string())
    }

    fn reject_param_name_junk(&mut self, t: &Token, ty: &str) -> String {
        let boundary = matches!(
            t.kind,
            Kind::Comma
                | Kind::RParen
                | Kind::Newline
                | Kind::EOF
                | Kind::LBrace
                | Kind::RBrace
                | Kind::Arrow
        );
        if boundary {
            return String::new();
        }
        while !matches!(
            self.peek().kind,
            Kind::Comma | Kind::RParen | Kind::Newline | Kind::EOF
        ) {
            self.advance();
        }
        self.errors.push(Diagnostic {
            pos: t.pos,
            warn: false,
            info: false,
            message: format!(
                "参数声明必须是 `{} #name`{}；类型之后多出的 `{}` 不是注释名",
                ty.trim(),
                if t.value == "inplace" {
                    "，且 `inplace` 写在类型之前：`inplace <类型> #name`"
                } else {
                    ""
                },
                t.value
            ),
            source: String::new(),
            src_file: String::new(),
            src_name: String::new(),
        });
        String::new()
    }

    fn check_param_types(&mut self, sig: &FuncSig, site: SignatureSite) {
        for param in sig.params.iter().chain(sig.returns.iter()) {
            let members: Vec<&str> = param.ty.split('|').collect();
            if members.len() > 1 && members.iter().skip(1).any(|m| m.trim().starts_with('*')) {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    warn: false,
                    info: false,
                    message: format!(
                        "参数 {:?}: `*` 作用于整个类型表达式，不能逐成员写 —— 写 `{}`",
                        param.name,
                        {
                            let stripped: Vec<&str> = members
                                .iter()
                                .map(|m| m.trim().trim_start_matches('*'))
                                .collect();
                            format!("*{} #{}", stripped.join("|"), param.name)
                        }
                    ),
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
        for param in &sig.params {
            if !is_value_container_ty(&param.ty) || !param.by_ref.is_empty() {
                continue;
            }
            let pointer_form = param
                .ty
                .split('|')
                .map(|a| format!("*{a}"))
                .collect::<Vec<_>>()
                .join("|");
            self.errors.push(Diagnostic {
                pos: Pos { line: 0, col: 0 },
                message: format!(
                    "func {}: param {:?}: 值复制参数只能是字符串、数值或 bool —— 容器请写 `{} #{}`",
                    sig.name, param.name, pointer_form, param.name
                ),
                warn: false,
                info: false,
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
        }
        for ret in &sig.returns {
            if is_value_container_ty(&ret.ty) && ret.by_ref.is_empty() {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!(
                        "func {}: return value {:?}: 值容器类型只能按地址传递 —— 写 `{:?}`",
                        sig.name,
                        ret.name,
                        ret.ty
                            .split('|')
                            .map(|a| {
                                if !a.starts_with('*') && (a.starts_with('/') || super::kvkind::is_map_langtype(a)) {
                                    format!("*{a}")
                                } else {
                                    a.to_string()
                                }
                            })
                            .collect::<Vec<_>>()
                            .join("|")
                    ),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
        for param in &sig.params {
            let ty = param.ty.strip_suffix("...").unwrap_or(&param.ty);
            if !crate::langtype::valid_langtype(ty) {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!(
                        "func {}: param {:?}: {} (got {:?})",
                        sig.name,
                        param.name,
                        type_error(&param.ty),
                        param.ty
                    ),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            } else if site == SignatureSite::Rwfunc && crate::langtype::has_union(ty) {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!(
                        "func {}: param {:?}: rwfunc parameter must be a single type, \
                         a union is not allowed (got {:?})",
                        sig.name, param.name, param.ty
                    ),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
        for ret in &sig.returns {
            let ty = ret.ty.strip_suffix("...").unwrap_or(&ret.ty);
            if !crate::langtype::valid_langtype(ty) {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!(
                        "func {}: return value {:?}: {} (got {:?})",
                        sig.name,
                        ret.name,
                        type_error(&ret.ty),
                        ret.ty
                    ),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            } else if site == SignatureSite::Rwfunc && crate::langtype::has_union(ty) {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!(
                        "func {}: return value {:?}: rwfunc return type must be a single type, \
                         a union is not allowed (got {:?})",
                        sig.name, ret.name, ret.ty
                    ),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
        for param in &sig.params {
            if !param.has_ty {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!("func {}: param {:?} has no type annotation — every parameter must declare its type (e.g. {}:int64) or explicitly write {}: for unconstrained (empty kindexp)", sig.name, param.name, param.name, param.name),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
        for ret in &sig.returns {
            if !ret.has_ty {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!("func {}: return value {:?} has no type annotation — every return value must declare its type (e.g. {}:int64) or explicitly write {}: for unconstrained (empty kindexp)", sig.name, ret.name, ret.name, ret.name),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
    }

    fn check_variadic(&mut self, sig: &FuncSig) {
        let last = sig.params.len().saturating_sub(1);
        for (i, p) in sig.params.iter().enumerate() {
            if p.ty.ends_with("...") && i != last {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!(
                        "func {}: variadic param {:?} must be the last read-param",
                        sig.name, p.name
                    ),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
        for r in &sig.returns {
            if r.ty.ends_with("...") {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!(
                        "func {}: write-param {:?} cannot be variadic",
                        sig.name, r.name
                    ),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
    }

    fn check_param_dup(&mut self, sig: &FuncSig) {
        let mut reads = std::collections::HashSet::new();
        let mut writes = std::collections::HashSet::new();
        let err = |p: &mut Self, msg: String| {
            p.errors.push(Diagnostic {
                pos: Pos { line: 0, col: 0 },
                message: msg,
                warn: false,
                info: false,
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
        };
        let named = |p: &Param| !p.name.is_empty();
        for p in sig.params.iter().filter(|p| named(p)) {
            if !reads.insert(p.name.as_str()) {
                err(self, format!("func {}: duplicate param {:?} in read-params — read-params, write-params and their union must all be name-unique (a name is an address)", sig.name, p.name));
            }
        }
        for r in sig.returns.iter().filter(|r| named(r)) {
            if reads.contains(r.name.as_str()) {
                err(self, format!("func {}: param {:?} appears in both read-params and write-params — a param is either read-only or write-only, pick one", sig.name, r.name));
            } else if !writes.insert(r.name.as_str()) {
                err(self, format!("func {}: duplicate param {:?} in write-params — read-params, write-params and their union must all be name-unique (a name is an address)", sig.name, r.name));
            }
        }
    }

    fn parse_body(&mut self) -> Vec<Stmt> {
        let mut stmts = Vec::new();
        loop {
            let mut comments = self.collect_leading_comments();
            let t = self.peek();
            if t.kind == Kind::RBrace || t.kind == Kind::EOF {
                break;
            }
            let before = self.pos;
            for st in self.parse_stmt() {
                let cs = std::mem::take(&mut comments);
                stmts.push(attach_comments(st, cs));
            }
            if self.pos == before {
                let bad = self.advance();
                self.errors.push(Diagnostic {
                    pos: bad.pos,
                    message: format!("unexpected token {} {:?} in block", bad.kind, bad.value),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
        stmts
    }

    fn parse_stmt(&mut self) -> Vec<Stmt> {
        if self.peek_at(1).kind == Kind::Colon {
            if self.next_statement_token(2).kind == Kind::LBrace {
                return vec![self.parse_block_label()];
            }
            if self.peek_at(2).kind == Kind::Arrow && self.peek_at(2).value == "=" {
                self.errors.push(Diagnostic {
                    pos: self.peek().pos,
                    message: "empty kindexp is only allowed in signature slots (`name:`); \
                              变量标注必须写具体类型"
                        .to_string(),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
                while self.peek().kind != Kind::Newline && self.peek().kind != Kind::EOF {
                    self.advance();
                }
                return Vec::new();
            }
        }
        match self.peek().kind {
            Kind::If => vec![self.parse_if()],
            Kind::For => vec![self.parse_for()],
            Kind::While => vec![self.parse_while()],
            Kind::Break | Kind::Continue => {
                let t = self.advance();
                self.eat(Kind::Newline);
                if self.flow.loop_depth == 0 {
                    let kw = if t.kind == Kind::Break {
                        "break"
                    } else {
                        "continue"
                    };
                    self.error_at(
                        t.pos,
                        format!("{kw} outside loop (only allowed inside while/for)"),
                    );
                }
                if t.kind == Kind::Break {
                    vec![Stmt::Break(ast::BreakStmt {
                        comments: Vec::new(),
                    })]
                } else {
                    vec![Stmt::Continue(ast::ContinueStmt {
                        comments: Vec::new(),
                    })]
                }
            }
            _ => self
                .parse_inst()
                .into_iter()
                .map(Stmt::Instruction)
                .collect(),
        }
    }

    fn parse_if(&mut self) -> Stmt {
        self.advance();
        let cond = self.parse_cond_inst();
        self.skip_newlines_and_comments();
        self.expect(Kind::LBrace);
        let then_ = self.parse_body();
        self.expect(Kind::RBrace);
        self.skip_newlines_and_comments();

        if self.peek().kind == Kind::Else && self.peek_at(1).kind == Kind::If {
            let els = self.parse_elif_chain();
            return Stmt::If(ast::IfStmt {
                comments: Vec::new(),
                cond,
                then_,
                else_: els,
            });
        }
        if self.peek().kind == Kind::Else {
            self.advance();
            self.skip_newlines_and_comments();
            self.expect(Kind::LBrace);
            let els = self.parse_body();
            self.expect(Kind::RBrace);
            return Stmt::If(ast::IfStmt {
                comments: Vec::new(),
                cond,
                then_,
                else_: els,
            });
        }
        Stmt::If(ast::IfStmt {
            comments: Vec::new(),
            cond,
            then_,
            else_: Vec::new(),
        })
    }

    fn parse_elif_chain(&mut self) -> Vec<Stmt> {
        self.advance();
        self.advance();
        let cond = self.parse_cond_inst();
        self.skip_newlines_and_comments();
        self.expect(Kind::LBrace);
        let body = self.parse_body();
        self.expect(Kind::RBrace);
        self.skip_newlines_and_comments();

        if self.peek().kind == Kind::Else && self.peek_at(1).kind == Kind::If {
            let chain = self.parse_elif_chain();
            return vec![Stmt::If(ast::IfStmt {
                comments: Vec::new(),
                cond,
                then_: body,
                else_: chain,
            })];
        }
        if self.peek().kind == Kind::Else {
            self.advance();
            self.skip_newlines_and_comments();
            self.expect(Kind::LBrace);
            let els = self.parse_body();
            self.expect(Kind::RBrace);
            return vec![Stmt::If(ast::IfStmt {
                comments: Vec::new(),
                cond,
                then_: body,
                else_: els,
            })];
        }
        vec![Stmt::If(ast::IfStmt {
            comments: Vec::new(),
            cond,
            then_: body,
            else_: Vec::new(),
        })]
    }

    fn parse_for(&mut self) -> Stmt {
        let pos = self.advance().pos;
        self.expect(Kind::LParen);
        let mut var = String::new();
        let t = self.peek();
        if t.kind == Kind::Ident || t.kind == Kind::Literal {
            var = self.advance().value;
            if self.peek().kind == Kind::Colon {
                self.advance();
                if self.peek().kind == Kind::Ident {
                    self.advance();
                }
            }
        }
        if self.peek().kind == Kind::Ident && self.peek().value == "in" {
            self.advance();
        }
        let mut iter = ast::leaf("");
        if self.peek().kind != Kind::RParen && self.peek().kind != Kind::EOF {
            iter = self.parse_pratt(0).unwrap_or_else(|| ast::leaf(""));
        }
        self.check_sparse_usage(&iter, true);
        self.expect(Kind::RParen);
        self.skip_newlines_and_comments();
        self.expect(Kind::LBrace);
        self.flow.loop_depth += 1;
        let body = self.parse_body();
        self.flow.loop_depth -= 1;
        self.expect(Kind::RBrace);
        Stmt::For(ast::ForStmt {
            pos,
            comments: Vec::new(),
            var,
            iter,
            body,
        })
    }

    fn dispatch_struct_literal(&mut self, inst: &mut Instruction) {
        let is_named_map = inst
            .expr
            .as_ref()
            .is_some_and(|e| e.op == "map/new" && e.named_members);
        let is_empty_map = inst
            .expr
            .as_ref()
            .is_some_and(|e| e.op == "map/new" && e.args.is_empty());
        if !is_named_map && !is_empty_map {
            return;
        }
        let ty = inst.write_types.first().map(String::as_str).unwrap_or("");
        if !ty.starts_with('/') {
            return;
        }
        let e = inst.expr.take().unwrap();
        let mut args = vec![ast::str_lit(ty)];
        args.extend(e.args);
        inst.expr = Some(ast::call(
            "struct/new",
            args,
        ));
    }

    fn check_sparse_usage(&mut self, e: &Expr, top_legal: bool) {
        let top_is_sparse = e.op == "map/new";
        let bad = if top_is_sparse && top_legal {
            e.args.iter().any(expr_contains_sparse)
        } else {
            expr_contains_sparse(e)
        };
        if bad {
            let t = self.peek();
            self.errors.push(Diagnostic {
                pos: t.pos,
                warn: false,
                info: false,
                message: "scattered-key array literal {...} is only allowed as an assignment right-hand side (x = {...}) or a for-in source".to_string(),
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
        }
    }

    fn parse_while(&mut self) -> Stmt {
        self.advance();
        let cond = self.parse_cond_inst();
        self.skip_newlines_and_comments();
        self.expect(Kind::LBrace);
        self.flow.loop_depth += 1;
        let body = self.parse_body();
        self.flow.loop_depth -= 1;
        self.expect(Kind::RBrace);
        Stmt::While(ast::WhileStmt {
            comments: Vec::new(),
            cond,
            body,
        })
    }

    fn parse_block_label(&mut self) -> Stmt {
        let t = self.advance();
        let label = t.value;
        self.flow.labels.push((label.clone(), t.pos));
        self.advance();
        self.skip_newlines_and_comments();
        self.expect(Kind::LBrace);
        let body = self.parse_body();
        self.expect(Kind::RBrace);
        Stmt::Scope(ast::ScopeStmt {
            comments: Vec::new(),
            label,
            body,
            synthetic: false,
        })
    }

    fn parse_cond_inst(&mut self) -> Option<Instruction> {
        self.expect(Kind::LParen);
        let mut inst = Instruction { pos: self.peek().pos, ..Instruction::default() };
        inst.expr = self.parse_pratt(0);
        self.expect(Kind::RParen);
        Some(inst)
    }


    fn parse_inst(&mut self) -> Vec<Instruction> {
        let start_pos = self.peek().pos;
        let mut inst = Instruction::default();
        let mut multi: Vec<Instruction> = Vec::new();

        match self.find_top_level_arrow() {
            Some(v) if v == "=" => {
                inst.arrow_left = true;
                let (writes, wtypes) = self.collect_write_list();
                self.expect(Kind::Arrow);
                let reads = self.parse_read_list();
                if reads.len() > 1 {
                    multi = self.expand_multi(reads, &writes, &wtypes, true);
                } else {
                    inst.writes = writes;
                    inst.write_types = wtypes;
                    inst.expr = reads.into_iter().next().flatten();
                    self.dispatch_struct_literal(&mut inst);
                    self.lower_array_fill(&mut inst);
                    self.desugar_subscript_write(&mut inst);
                    self.desugar_member_write(&mut inst);
                }
            }
            Some(_) => {
                let reads = self.parse_read_list();
                self.expect(Kind::Arrow);
                let (writes, wtypes) = self.collect_write_list();
                if reads.len() > 1 {
                    multi = self.expand_multi(reads, &writes, &wtypes, false);
                } else {
                    inst.expr = reads.into_iter().next().flatten();
                    inst.writes = writes;
                    inst.write_types = wtypes;
                    self.dispatch_struct_literal(&mut inst);
                    self.desugar_subscript_write(&mut inst);
                    self.desugar_member_write(&mut inst);
                }
            }
            None => {
                if self.peek().kind == Kind::Ident && self.peek_at(1).kind == Kind::Colon {
                    let (name, typ) = self.parse_write_slot();
                    inst.writes = vec![name];
                    inst.write_types = vec![typ];
                    inst.expr = Some(ast::call("compactarray/new", Vec::new()));
                } else {
                    inst.expr = self.parse_pratt(0);
                }
            }
        }

        if self.peek().kind == Kind::Comment {
            self.advance();
        }
        if !matches!(self.peek().kind, Kind::RBrace | Kind::EOF) {
            self.expect(Kind::Newline);
        }

        let mut out = if multi.is_empty() { vec![inst] } else { multi };
        for k in 0..out.len() {
            let i = std::mem::take(&mut out[k]);
            self.check_write_type_match(&i);
            let top_legal = i.writes.len() == 1;
            if let Some(e) = &i.expr {
                self.check_sparse_usage(e, top_legal);
                if matches!(e.op.trim_start_matches("/lib/"), "_goto" | "_branch") {
                    self.flow.jumps.push((e.clone(), start_pos));
                }
            }
            out[k] = i;
        }
        for inst in &mut out {
            if inst.pos.line == 0 {
                inst.pos = start_pos;
            }
        }
        out.retain(|i| i.expr.is_some() || !i.writes.is_empty());
        out
    }

    fn parse_read_list(&mut self) -> Vec<Option<Expr>> {
        let mut reads = Vec::new();
        loop {
            reads.push(self.parse_pratt(0));
            if self.peek().kind == Kind::Comma {
                self.advance();
            } else {
                break;
            }
        }
        reads
    }

    fn expand_multi(
        &mut self,
        reads: Vec<Option<Expr>>,
        writes: &[String],
        wtypes: &[String],
        arrow_left: bool,
    ) -> Vec<Instruction> {
        if reads.len() != writes.len() {
            let pos = self.peek().pos;
            self.errors.push(Diagnostic {
                pos,
                warn: false,
                info: false,
                message: format!(
                    "multi-assignment arity mismatch: {} reads vs {} writes",
                    reads.len(),
                    writes.len()
                ),
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
            return Vec::new();
        }
        let mut out = Vec::with_capacity(reads.len());
        for (r, (w, wt)) in reads
            .into_iter()
            .zip(writes.iter().cloned().zip(wtypes.iter().cloned()))
        {
            let mut i = Instruction {
                comments: Vec::new(),
                expr: r,
                writes: vec![w],
                write_types: vec![wt],
                arrow_left,
                operand_kind: String::new(),
                pos: Pos::default(),
            };
            self.dispatch_struct_literal(&mut i);
            self.lower_array_fill(&mut i);
            self.desugar_subscript_write(&mut i);
            self.desugar_member_write(&mut i);
            out.push(i);
        }
        out
    }

    fn find_top_level_arrow(&self) -> Option<String> {
        let mut depth = 0i32;
        for tok in &self.tokens[self.pos..] {
            match tok.kind {
                Kind::LParen | Kind::LBrace => depth += 1,
                Kind::RParen => depth -= 1,
                Kind::RBrace => {
                    if depth == 0 {
                        return None;
                    }
                    depth -= 1;
                }
                Kind::Arrow => {
                    if depth == 0 {
                        return Some(tok.value.clone());
                    }
                }
                Kind::Newline | Kind::Comment => {
                    if depth == 0 {
                        return None;
                    }
                }
                Kind::EOF => return None,
                _ => {}
            }
        }
        None
    }

    fn parse_pratt(&mut self, min_prec: i32) -> Option<Expr> {
        let mut left = self.parse_primary_expr()?;
        loop {
            if self.peek().kind == Kind::PathSeparator {
                if let Some(name) = bare_ptr_param(self, &left) {
                    let part = if self.peek_at(1).kind == Kind::LBrack { "坐标" } else { "成员" };
                    self.error_at(self.peek().pos, format!("对指针类型的{part}访问必须显式解引用：写 (*{name})/…"));
                }
                let mut args = vec![left];
                while self.eat(Kind::PathSeparator) {
                    args.push(self.member_segment()?);
                }
                left = ast::call(MEMBER_READ_OP, args);
                continue;
            }
            if self.peek().kind == Kind::LBrack {
                if let Some(name) = bare_ptr_param(self, &left) {
                    let pos = self.peek().pos;
                    self.errors.push(Diagnostic {
                        pos,
                        warn: false,
                        info: false,
                        message: format!("对指针类型的坐标访问必须显式解引用：写 (*{name})[i]"),
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                }
                self.advance();
                let mut indices = Vec::new();
                while self.peek().kind != Kind::RBrack && self.peek().kind != Kind::EOF {
                    if self.eat(Kind::Comma) {
                        continue;
                    }
                    self.parse_list_item(&mut indices, "subscript");
                }
                self.expect(Kind::RBrack);
                let is_path = left.is_leaf() && left.val.starts_with('/');
                let mut args = vec![left];
                args.extend(indices);
                left = ast::call(
                    if is_path {
                        MEMBER_READ_OP
                    } else {
                        "compactarray/at"
                    },
                    args,
                );
                continue;
            }
            let t = self.peek();
            if t.kind != Kind::Ident {
                break;
            }
            let e = symbol::lookup(&t.value);
            let prec = e.precedence;
            if prec == 0 {
                if e.unary && !e.word.is_empty() {
                    let hint = if e.word == "pointer" {
                        "（乘号用 ×）"
                    } else {
                        "（该一元算子不支持中缀）"
                    };
                    self.errors.push(Diagnostic {
                        pos: t.pos,
                        warn: false,
                        message: format!("一元算子 {:?} 出现在操作数之后{hint}", t.value),
                        info: false,
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                    return None;
                }
                break;
            }
            if prec <= min_prec {
                break;
            }
            let op = self.advance().value;
            let right = self.parse_pratt(prec)?;
            left = ast::call(&op, vec![left, right]);
        }
        Some(left)
    }

    fn parse_primary_expr(&mut self) -> Option<Expr> {
        let t = self.peek();
        match t.kind {
            Kind::Arrow
            | Kind::RParen
            | Kind::RBrack
            | Kind::Newline
            | Kind::RBrace
            | Kind::EOF
            | Kind::Comma
            | Kind::Comment => return None,
            _ => {}
        }

        if t.kind == Kind::Ident && is_unary_prefix_op(&t.value) {
            self.advance();
            if symbol::lookup(&t.value).word == "sub" {
                let next = self.peek();
                if next.kind == Kind::Literal
                    && !next.value.is_empty()
                    && next.value.as_bytes()[0].is_ascii_digit()
                {
                    let lit = self.advance();
                    let neg = format!("-{}", lit.value);
                    if is_float_literal(&neg) {
                        return Some(ast::float_lit(&neg));
                    }
                    return Some(ast::int_lit(&neg));
                }
            }
            if symbol::lookup(&t.value).word == "add" {
                return self.parse_pratt(UNARY_PREC);
            }
            if symbol::lookup(&t.value).word == "pointer" {
                let arg = self.parse_pratt(UNARY_PREC)?;
                self.check_deref_operand(&arg, t.pos);
                return Some(ast::call(ast::DEREF_OP, vec![arg]));
            }
            if symbol::lookup(&t.value).word == "bitand" {
                let arg = self.parse_pratt(UNARY_PREC)?;
                let op = "key/abs";
                if arg.op == ast::MEMBER_READ_OP && arg.args.len() >= 2 {
                    return Some(ast::call(op, arg.args));
                }
                return Some(ast::call(op, vec![arg]));
            }
            let arg = self.parse_pratt(UNARY_PREC)?;
            return Some(ast::call(&t.value, vec![arg]));
        }

        if t.kind == Kind::LBrack {
            self.advance();
            let mut elems = Vec::new();
            let mut fill = false;
            while self.peek().kind != Kind::RBrack && self.peek().kind != Kind::EOF {
                if self.eat(Kind::Comma) {
                    continue;
                }
                if self.peek().kind == Kind::Ident && self.peek().value == "..." {
                    self.advance();
                    fill = true;
                    break;
                }
                self.parse_list_item(&mut elems, "array literal");
            }
            self.expect(Kind::RBrack);
            if fill {
                if elems.len() != 1 {
                    self.errors.push(Diagnostic {
                        pos: t.pos,
                        warn: false,
                        info: false,
                        message: "fill array [v...] requires exactly one fill value".to_string(),
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                }
                return Some(ast::call("compactarray/fill", elems));
            }
            if let Some(bad) = elems.iter().find(|e| e.is_leaf() && e.quote != 0) {
                self.errors.push(Diagnostic {
                    pos: t.pos,
                    warn: false,
                    info: false,
                    message: format!(
                        "compact array [...] cannot hold variable-length string element {:?}; use a scattered-key array {{...}} for string arrays",
                        bad.val
                    ),
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
            return Some(ast::call("compactarray/new", elems));
        }

        let mut end = 1;
        while self.peek_at(end).kind == Kind::PathSeparator && self.peek_at(end + 1).kind == Kind::Ident {
            end += 2;
        }
        if t.kind == Kind::Ident && self.peek_at(end).kind == Kind::LBrace {
            let path = keytree::lib_symbol(&self.qualified_name());
            let mut args = vec![ast::str_lit(&path)];
            self.advance();
            loop {
                while matches!(
                    self.peek().kind,
                    Kind::Newline | Kind::Comma | Kind::Comment
                ) {
                    self.advance();
                }
                if self.peek().kind == Kind::RBrace || self.peek().kind == Kind::EOF {
                    break;
                }
                if self.peek().kind != Kind::Ident {
                    let bt = self.peek();
                    self.errors.push(Diagnostic {
                        pos: bt.pos,
                        warn: false,
                        info: false,
                        message: format!("struct literal: expected field name, got {:?}", bt.value),
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                    break;
                }
                let key = self.advance().value;
                if !(self.peek().kind == Kind::Arrow && self.peek().value == "=") {
                    let bt = self.peek();
                    self.errors.push(Diagnostic {
                        pos: bt.pos,
                        warn: false,
                        info: false,
                        message: format!("struct literal: expected '=' after {key:?}"),
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                    break;
                }
                self.advance();
                let val = match self.parse_pratt(0) {
                    Some(v) => v,
                    None => break,
                };
                args.push(ast::str_lit(&key));
                args.push(val);
            }
            self.expect(Kind::RBrace);
            return Some(ast::call(
                "struct/new",
                args,
            ));
        }

        if t.kind == Kind::LBrace {
            let mut j = 1isize;
            while self.peek_at(j).kind == Kind::Newline || self.peek_at(j).kind == Kind::Comment {
                j += 1;
            }
            let named = self.peek_at(j).kind == Kind::Ident
                && self.peek_at(j + 1).kind == Kind::Arrow
                && self.peek_at(j + 1).value == "=";
            self.advance();
            let mut elems = Vec::new();
            loop {
                while matches!(
                    self.peek().kind,
                    Kind::Newline | Kind::Comma | Kind::Comment
                ) {
                    self.advance();
                }
                if self.peek().kind == Kind::RBrace || self.peek().kind == Kind::EOF {
                    break;
                }
                if named {
                    let key = self.advance().value;
                    self.advance();
                    let Some(val) = self.parse_pratt(0) else {
                        break;
                    };
                    elems.push(ast::str_lit(&key));
                    elems.push(val);
                } else {
                    match self.parse_pratt(0) {
                        Some(e) => elems.push(e),
                        None => break,
                    }
                }
            }
            self.expect(Kind::RBrace);
            return Some(Expr { named_members: named, ..ast::call("map/new", elems) });
        }

        if t.kind == Kind::LParen {
            self.advance();
            let expr = self.parse_pratt(0);
            self.expect(Kind::RParen);
            return expr;
        }

        if self.peek_at(end).kind == Kind::LParen {
            let name = self.qualified_name();
            if name == "return" {
                let pos = self
                    .tokens
                    .get(self.pos.saturating_sub(1))
                    .map(|t| t.pos)
                    .unwrap_or(Pos { line: 0, col: 0 });
                self.errors.push(Diagnostic {
                    pos,
                    message: "return 不接受参数；直接写 return 即可，返回值通过写参零拷贝传递"
                        .to_string(),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
            self.advance();
            let mut args = Vec::new();
            while self.peek().kind != Kind::RParen && self.peek().kind != Kind::EOF {
                if self.eat(Kind::Comma) {
                    continue;
                }
                self.parse_list_item(&mut args, "argument list");
            }
            self.expect(Kind::RParen);
            return Some(explicit_source_call(&name, args));
        }

        let t = self.advance();
        if t.kind == Kind::Literal {
            let v = t.value;
            if t.quote == b'"' {
                return Some(ast::str_lit(&v));
            }
            if t.quote == b'r' {
                return Some(ast::raw_str(&v));
            }
            if !v.is_empty() && v.as_bytes()[0] == b'/' {
                return Some(ast::leaf(&v));
            }
            if !v.is_empty() && v.as_bytes()[0].is_ascii_digit() {
                if !is_numeric_literal(&v) {
                    self.errors.push(Diagnostic {
                        pos: t.pos,
                        message: format!("invalid numeric literal {v:?}"),
                        warn: false,
                        info: false,
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                    return Some(ast::leaf(&v));
                }
                if is_float_literal(&v) {
                    return Some(ast::float_lit(&v));
                }
                return Some(ast::int_lit(&v));
            }
            return Some(ast::str_lit(&v));
        }
        if t.kind == Kind::Return {
            let next = self.peek();
            match next.kind {
                Kind::Newline
                | Kind::EOF
                | Kind::RBrace
                | Kind::RParen
                | Kind::RBrack
                | Kind::Comma
                | Kind::Arrow
                | Kind::Comment => {}
                _ => {
                    self.errors.push(Diagnostic {
                        pos: next.pos,
                        message: "return cannot take a value — use write-params for output"
                            .to_string(),
                        warn: false,
                        info: false,
                        source: String::new(),
                        src_file: String::new(),
                        src_name: String::new(),
                    });
                }
            }
        }
        if t.kind == Kind::Ident && t.value == "null" {
            self.errors.push(Diagnostic {
                pos: t.pos,
                message: "null 不是合法字面量；空值只有 None".to_string(),
                warn: false,
                info: false,
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
        }
        Some(ast::leaf(&t.value))
    }


    fn dereferenced_base(&self) -> bool {
        self.peek().kind == Kind::LParen
            && self.peek_at(1).value == ast::DEREF_OP
            && self.peek_at(2).kind == Kind::Ident
            && self.peek_at(3).kind == Kind::RParen
            && matches!(self.peek_at(4).kind, Kind::PathSeparator | Kind::LBrack)
    }

    fn collect_write_list(&mut self) -> (Vec<String>, Vec<String>) {
        let grouped = !self.dereferenced_base() && self.eat(Kind::LParen);
        let mut writes = Vec::new();
        let mut types = Vec::new();
        loop {
            let token = self.peek();
            match token.kind {
                Kind::Comma => { self.advance(); continue; }
                Kind::Comment | Kind::Newline if grouped => { self.advance(); continue; }
                Kind::LParen if self.dereferenced_base() => {}
                Kind::Ident if self.peek_at(1).kind == Kind::LParen => {
                    self.error_at(token.pos, "function call in write slot".to_string());
                    break;
                }
                Kind::Ident | Kind::Literal => {}
                _ => break,
            }
            let (name, ty) = self.parse_write_slot();
            writes.push(name);
            types.push(ty);
        }
        if grouped {
            self.expect(Kind::RParen);
        }
        (writes, types)
    }

    fn check_deref_operand(&mut self, arg: &Expr, pos: Pos) {
        if !arg.is_leaf() {
            return;
        }
        let msg = if arg.quote != 0 {
            "`*` 解引用要求 Ptr 槽（名字），不能作用于字符串字面量".to_string()
        } else if self.value_params.contains(&arg.val) {
            format!(
                "值复制参数不可解引用：只读，没有可写的目标（`{}` 是值复制形参）",
                arg.val
            )
        } else {
            return;
        };
        self.errors.push(Diagnostic {
            pos,
            message: msg,
            warn: false,
            info: false,
            source: String::new(),
            src_file: String::new(),
            src_name: String::new(),
        });
    }

    fn member_segment(&mut self) -> Option<Expr> {
        if self.eat(Kind::LBrack) {
            let mut coordinate = String::from("[");
            while !matches!(self.peek().kind, Kind::RBrack | Kind::Newline | Kind::EOF) {
                coordinate.push_str(&self.advance().value);
            }
            self.expect(Kind::RBrack);
            coordinate.push(']');
            return Some(ast::str_lit(&coordinate));
        }
        let dynamic = self.eat(Kind::LBrace);
        let segment = self.advance();
        if dynamic {
            self.expect(Kind::RBrace);
        }
        if !matches!(segment.kind, Kind::Ident | Kind::Literal)
            || matches!(segment.value.as_str(), "" | "." | "..")
            || segment.value.contains(['/', '{', '}'])
            || (segment.kind == Kind::Ident && !symbol::lookup(&segment.value).word.is_empty())
        {
            self.error_at(segment.pos, "expected a single path segment or {key}".to_string());
            return None;
        }
        Some(if dynamic && segment.kind == Kind::Ident {
            ast::leaf(&segment.value)
        } else {
            ast::str_lit(&segment.value)
        })
    }

    fn parse_write_slot(&mut self) -> (String, String) {
        let token = self.advance();
        let mut name = match token.kind {
            Kind::LParen => {
                self.advance();
                let pointer = self.advance().value;
                self.expect(Kind::RParen);
                format!("(*{pointer})")
            }
            Kind::Ident if token.value == ast::DEREF_OP => {
                let pointer = self.expect(Kind::Ident).value;
                if matches!(self.peek().kind, Kind::PathSeparator | Kind::LBrack) {
                    self.error_at(token.pos, format!("成员写用 (*{pointer})/name，下标写用 (*{pointer})[i]"));
                }
                format!("*{pointer}")
            }
            Kind::Literal => {
                if !token.value.starts_with('/') || (token.quote != 0 && self.peek().kind != Kind::PathSeparator) {
                    self.error_at(token.pos, format!("string {:?} is not a path; absolute paths must be unquoted", token.value));
                }
                token.value
            }
            _ => token.value,
        };
        if self.ptr_params.contains(&name) {
            let message = match self.peek().kind {
                Kind::PathSeparator => format!("对指针类型的成员访问必须显式解引用：写 (*{name})/name"),
                Kind::LBrack => format!("对指针类型的坐标访问必须显式解引用：写 (*{name})[i]"),
                _ => format!("写指针形参必须显式解引用：写 -> *{name}"),
            };
            self.error_at(token.pos, message);
        }
        while self.eat(Kind::PathSeparator) {
            let Some(segment) = self.member_segment() else { break };
            name.push('/');
            if segment.quote == 0 {
                name.push('{');
                name.push_str(&segment.val);
                name.push('}');
            } else {
                name.push_str(&segment.val);
            }
        }
        if self.eat(Kind::LBrack) {
            name.push('[');
            let mut depth = 1;
            while depth > 0 {
                match self.peek().kind {
                    Kind::RBrack => depth -= 1,
                    Kind::LBrack => depth += 1,
                    Kind::Newline | Kind::EOF | Kind::Arrow | Kind::RBrace => {
                        self.error_at(self.peek().pos, format!("unterminated `[` in write slot {name:?}"));
                        break;
                    }
                    _ => {}
                }
                name.push_str(&self.advance().value);
            }
        }
        let mut typ = String::new();
        if self.peek().kind == Kind::Colon {
            self.advance();
            typ = self.parse_type();
            if typ.is_empty() {
                self.errors.push(Diagnostic {
                    pos: self.peek().pos,
                    message: "empty kindexp is only allowed in signature slots (`name:`);                               变量/字面量标注必须写具体类型"
                        .to_string(),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
            if typ == "int" || typ == "float" {
                let pos = self.peek().pos;
                self.errors.push(Diagnostic {
                    pos,
                    message: format!(
                        "ambiguous type {typ:?} in write slot — use int64 or float64 instead"
                    ),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
        }
        (name, typ)
    }

    fn desugar_subscript_write(&mut self, inst: &mut Instruction) {
        if inst.writes.len() != 1 || !inst.writes[0].contains('[') {
            return;
        }
        let s = inst.writes[0].clone();
        let br = s.find('[').unwrap_or(s.len());
        let arr = &s[..br];
        if arr.ends_with('/') {
            return;
        }
        let idxs = s[br + 1..].strip_suffix(']').unwrap_or("");
        let arr_canonical = canonical_write_slot_text(arr);
        let e = inst.expr.take();
        let mut args = Vec::new();
        for idx in idxs.split(',').map(|x| x.trim()) {
            if !idx.is_empty() {
                args.push(ast::leaf(idx));
            }
        }
        args.push(e.unwrap_or(ast::leaf("")));
        inst.expr = Some(ast::call("compactarray/set", args));
        inst.writes = vec![arr_canonical];
        inst.write_types = Vec::new();
    }

    fn desugar_member_write(&mut self, inst: &mut Instruction) {
        if inst.writes.len() != 1 || !inst.writes[0].contains('/') {
            return;
        }
        let s = inst.writes[0].clone();
        if s.starts_with('/') {
            return;
        }
        let is_struct_new = inst
            .expr
            .as_ref()
            .map(|e| e.op == "struct/new")
            .unwrap_or(false);
        if is_struct_new && !s.contains('*') && !s.contains("/{") {
            let e = inst.expr.take().unwrap();
            let prototype = e
                .args
                .first()
                .filter(|a| a.quote != 0)
                .map(|a| a.val.clone())
                .unwrap_or_default();
            inst.expr = Some(ast::call("kvspace/cplist", vec![e]));
            inst.writes = vec![s.clone()];
            inst.write_types = if prototype.is_empty() {
                Vec::new()
            } else {
                vec![prototype]
            };
        }
    }

    fn lower_array_fill(&mut self, inst: &mut Instruction) {
        if inst.writes.len() != 1 {
            return;
        }
        let wt = inst.write_types.first().cloned().unwrap_or_default();
        let fixed = is_fixed_dim_array(&wt);
        let e = match &inst.expr {
            Some(e) => e,
            None => return,
        };
        if e.op == "compactarray/fill" {
            if !fixed {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    warn: false,
                    info: false,
                    message: format!(
                        "fill array [v...] needs a fixed-length array type, got {wt:?}"
                    ),
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
                return;
            }
            let mut args = vec![ast::str_lit(&wt)];
            args.extend(e.args.iter().cloned());
            inst.expr = Some(ast::call("compactarray/fill", args));
        } else if e.op == "compactarray/new" && e.args.is_empty() && fixed {
            inst.expr = Some(ast::call("compactarray/fill", vec![ast::str_lit(&wt)]));
        }
    }

    fn check_write_type_match(&mut self, inst: &Instruction) {
        let e = match &inst.expr {
            Some(e) => e,
            None => return,
        };
        let expr_is_array = e.op == "compactarray/new";
        let scalar_lit = expr_is_scalar_lit(e);

        for (j, wt) in inst.write_types.iter().enumerate() {
            if wt.is_empty() {
                continue;
            }
            let name = inst.writes.get(j).cloned().unwrap_or_default();
            if !is_array_langtype(wt) && expr_is_array {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!("write {name:?} declared scalar {wt} but assigned an array literal — use []{wt} instead"),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            } else if is_array_langtype(wt) && scalar_lit {
                self.errors.push(Diagnostic {
                    pos: Pos { line: 0, col: 0 },
                    message: format!("write {name:?} declared {wt} but assigned a scalar literal"),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            } else if !write_type_ok(wt, scalar_lit, expr_is_array) {
                self.push_unknown_type("write", &name, wt, Pos { line: 0, col: 0 });
            }
        }
    }

    fn push_unknown_type(&mut self, ctx: &str, name: &str, ty: &str, pos: Pos) {
        let disp = ty.strip_prefix("/lib/").unwrap_or(ty);
        self.errors.push(Diagnostic {
            pos,
            message: format!(
                "{ctx} {name:?}: unknown type {disp:?} — 不是已知种类名，\
                 kvlang 无 int/uint/float/num/char 家族简写，数字须带位宽\
                 （int8/int16/int32/int64、uint8/uint16/uint32/uint64、float32/float64），\
                 字符须带编码（char/utf8、char/utf32、char/ascii）"
            ),
            warn: false,
            info: false,
            source: String::new(),
            src_file: String::new(),
            src_name: String::new(),
        });
    }
}


const UNARY_PREC: i32 = 150;

fn is_unary_prefix_op(s: &str) -> bool {
    symbol::lookup(s).unary
}

fn is_numeric_literal(v: &str) -> bool {
    if v.is_empty() {
        return false;
    }
    let c0 = v.as_bytes()[0];
    if !c0.is_ascii_digit() {
        return false;
    }
    v.parse::<f64>().is_ok()
}

fn is_float_literal(v: &str) -> bool {
    v.contains('.') || v.contains('e') || v.contains('E')
}

fn expr_contains_sparse(e: &Expr) -> bool {
    e.op == "map/new" || e.args.iter().any(expr_contains_sparse)
}

fn attach_comments(st: Stmt, comments: Vec<String>) -> Stmt {
    if comments.is_empty() {
        return st;
    }
    let mut st = st;
    match &mut st {
        Stmt::Instruction(s) => s.comments = comments,
        Stmt::If(s) => s.comments = comments,
        Stmt::For(s) => s.comments = comments,
        Stmt::While(s) => s.comments = comments,
        Stmt::Break(s) => s.comments = comments,
        Stmt::Continue(s) => s.comments = comments,
        Stmt::Scope(s) => s.comments = comments,
    }
    st
}

fn is_array_langtype(t: &str) -> bool {
    t.contains('[')
}

fn expr_is_scalar_lit(e: &Expr) -> bool {
    e.is_leaf()
        && e.lit != ast::LitKind::LitNone
        && e.lit != ast::LitKind::LitNil
        && e.lit != ast::LitKind::LitString
        && e.lit != ast::LitKind::LitRawString
}

fn write_type_ok(wt: &str, scalar_lit: bool, array_lit: bool) -> bool {
    if scalar_lit {
        super::langtype::is_plain_kind(wt)
    } else if array_lit {
        super::langtype::valid_langtype(wt)
    } else {
        true
    }
}

fn is_fixed_dim_array(t: &str) -> bool {
    let t = t.trim();
    if !t.starts_with('[') {
        return false;
    }
    let close = match t.find(']') {
        Some(i) => i,
        None => return false,
    };
    let dims = &t[1..close];
    if dims.is_empty() {
        return false;
    }
    dims.split(',')
        .all(|d| !d.trim().is_empty() && d.trim().bytes().all(|c| c.is_ascii_digit()))
}

fn is_value_container_ty(ty: &str) -> bool {
    ty.split('|').any(|a| a.starts_with('/') || super::kvkind::is_map_langtype(a))
}

fn type_error(_kind: &str) -> String {
    "unknown type — valid: int8/16/32/64, uint8/16/32/64, float32/64, bool, char/utf32, char, any, []T, [2,3]T, [?,N]T, A|B, 'key'value, /lib/Name".to_string()
}

fn type_has_any(raw: &str) -> bool {
    raw.split('|').any(|a| {
        let a = a.trim_start_matches(['*', '@']).trim_end_matches("...");
        let base = match a.rfind(']') {
            Some(i) => &a[i + 1..],
            None => a,
        };
        let base = base.rsplit('\'').next().unwrap();
        base == "any"
    })
}

fn bare_ptr_param(p: &Parser, e: &Expr) -> Option<String> {
    if !e.is_leaf() || e.quote != 0 {
        return None;
    }
    p.ptr_params.iter().find(|n| **n == e.val).cloned()
}

pub(crate) fn explicit_source_call(name: &str, arguments: Vec<Expr>) -> Expr {
    Expr {
        named_members: false,
        call_kind: if symbol::rwkernel_instruction_has_prefix(name) {
            ast::CallKind::Rwkernel
        } else if super::lower::is_cast_op(name)
            || matches!(name, "bool" | "char/utf8" | "char/utf32" | "char/ascii" | "map")
        {
            ast::CallKind::Syntax
        } else {
            ast::CallKind::Rwfunc
        },
        ..ast::call(name, arguments)
    }
}
