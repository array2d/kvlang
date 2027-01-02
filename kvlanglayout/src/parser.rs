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

pub fn check_architecture(architecture: &str) -> Result<(), String> {
    if architecture == "wasm32" {
        return Ok(());
    }
    if !matches!(architecture.split('/').next(), Some("cpu" | "gpu"))
        || !architecture.split('/').all(|part| part.starts_with(|c: char| c.is_ascii_lowercase())
            && part.bytes().all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || byte == b'_'))
    {
        return Err("必须是 wasm32 或以 cpu 或 gpu 开始的架构路径".into());
    }
    if let Some(language) = architecture.split('/').find(|part| ast::RWKERNEL_LANGUAGES.contains(part)) {
        return Err(format!("实现语言 {language} 不能作为架构路径段"));
    }
    if let Some(target) = architecture.strip_prefix("gpu/nvidia/") {
        if !target.strip_prefix("sm_").is_some_and(|code| !code.is_empty() && code.bytes().all(|b| b.is_ascii_digit())) {
            return Err("NVIDIA 目标须用 gpu/nvidia 或 gpu/nvidia/sm_ 后接计算能力编号，如 gpu/nvidia/sm_75".into());
        }
    }
    Ok(())
}

pub fn parse_code(src: &str) -> Result<(ast::File, Vec<Diagnostic>), String> {
    parse_in_library(src, None)
}

pub(crate) fn parse_in_library(src: &str, library: Option<&crate::Kv>) -> Result<(ast::File, Vec<Diagnostic>), String> {
    if src.trim().is_empty() {
        return Err("empty input".to_string());
    }
    let lines: Vec<String> = src.split('\n').map(|s| s.to_string()).collect();
    let mut p = Parser::new(src);
    let f = p.parse_file();
    let defined: std::collections::HashSet<_> = f.types.iter().map(ast::TypeDecl::qualified_name).collect();
    for (target, position) in std::mem::take(&mut p.references) {
        let name = super::langtype::named_element(&target).unwrap();
        if !defined.contains(name) && !library.is_some_and(|store| {
            store.langtype_of(&keytree::lib_symbol(name)) == crate::kvkind::KIND_DEF_LANGTYPE
        }) {
            let context = if f.structs.iter().flat_map(|declaration| &declaration.fields)
                .any(|field| field.ty == name) { "struct field: " } else { "" };
            p.error_at(position, format!("{context}unknown type {target:?}"));
        }
    }
    for d in &mut p.errors {
        if d.pos.line > 0 && (d.pos.line as usize) <= lines.len() {
            d.source = lines[(d.pos.line - 1) as usize].clone();
        }
        d.src_name = "<inline>".to_string();
    }
    Ok((f, p.errors))
}

pub fn parse_rwkernel_declaration(source: &str) -> Result<RwkernelDecl, Diagnostic> {
    let mut parser = Parser::new(source);
    let keyword = parser.expect(Kind::Ident);
    if keyword.value != "def" {
        parser.error_at(keyword.pos, "expected def".into());
    }
    let position = parser.peek().pos;
    let name = parser.qualified_name();
    if !symbol::rwkernel_instruction_has_prefix(&name) || symbol::rwkernel_instruction_basename(&name) == "_" {
        parser.error_at(position, "expected one rwkernel declaration".into());
    }
    let sig = parser.parse_signature(name);
    let architecture = parser.parse_architecture(&sig.name);
    parser.expect(Kind::EOF);
    match parser.errors.into_iter().find(|item| !item.warn && !item.info) {
        Some(error) => Err(error),
        None => Ok(RwkernelDecl { sig, architecture }),
    }
}

struct Parser {
    tokens: Vec<Token>,
    pos: usize,
    errors: Vec<Diagnostic>,
    ptr_params: Vec<String>,
    references: std::collections::BTreeMap<String, Pos>,
    flow: FlowCtx,
}

#[derive(Default)]
struct FlowCtx {
    loop_depth: u32,
    labels: Vec<(String, Pos)>,
    jumps: Vec<(Expr, Pos)>,
}

fn valid_segment(segment: &Token) -> bool {
    matches!(segment.kind, Kind::Ident | Kind::Literal)
        && !matches!(segment.value.as_str(), "" | "." | "..")
        && !segment.value.contains(['/', '{', '}'])
        && (segment.kind != Kind::Ident || symbol::lookup(&segment.value).word.is_empty())
}

struct WriteSlot {
    name: String,
    datatype: String,
    indices: Vec<Expr>,
}

impl WriteSlot {
    fn assign(mut self, value: Expr) -> Instruction {
        let (expression, write_types) = if self.indices.is_empty() {
            (value, vec![self.datatype])
        } else {
            self.indices.push(value);
            (ast::call("ndarray/set", self.indices), Vec::new())
        };
        Instruction {
            binding: if expression.explicit_call() { ast::WriteBinding::Assignment } else { ast::WriteBinding::Implicit },
            writes: vec![self.name],
            write_types,
            expr: Some(expression),
            ..Instruction::default()
        }
    }
}

impl Parser {
    fn new(source: &str) -> Self {
        let (tokens, errors) = scan_with_diags(source);
        Self { tokens, pos: 0, errors, ptr_params: Vec::new(), flow: FlowCtx::default(), references: Default::default() }
    }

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
            self.error_at(t.pos, format!("expected {k}, got {} {:?}", t.kind, t.value));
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

            if self.starts_library() {
                self.parse_lib_body(&mut f, "");
            } else if self.peek().kind == Kind::Ident && self.peek().value == "def" {
                self.parse_definition(&mut f, "", comments);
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
                let before = self.pos;
                let mut instructions = self.parse_inst();
                if let Some(first) = instructions.first_mut() {
                    first.comments = comments;
                }
                f.top_level_calls.extend(instructions);
                if self.pos == before {
                    let token = self.advance();
                    self.error_at(token.pos, format!("unexpected token {} {:?} at top level", token.kind, token.value));
                }
            }
        }
        self.finish_flow(FlowCtx::default());
        f
    }

    fn name_segment_at(&self, offset: isize) -> bool {
        let token = self.peek_at(offset);
        if token.kind == Kind::Ident { return true; }
        token.kind == Kind::Literal && token.quote == 0 && self.peek_at(offset + 1).kind == Kind::LParen
            && super::scanner::is_function_number(&token.value)
    }

    fn qualified_name(&mut self) -> String {
        let mut name = String::new();
        loop {
            let valid = self.name_segment_at(0);
            let segment = self.advance();
            if segment.value.starts_with('/') {
                self.error_at(segment.pos, format!("名称 {} 必须写成去掉 /lib/ 前缀的完整路径", segment.value));
            } else if !valid || !valid_segment(&segment) {
                self.error_at(segment.pos, format!("名称路径段 {:?} 无效", segment.value));
            }
            name.push_str(&segment.value);
            if self.peek().kind != Kind::PathSeparator || !self.name_segment_at(1) {
                return name;
            }
            self.advance();
            name.push('/');
        }
    }

    fn eat_group_suffix(&mut self) -> bool {
        self.eat(Kind::GroupSuffix) || self.eat(Kind::PathSeparator)
    }

    fn starts_library(&self) -> bool {
        let keyword = self.peek();
        keyword.kind == Kind::Ident && keyword.value == "lib" && self.peek_at(1).kind == Kind::Ident
    }

    fn parse_lib_body(&mut self, file: &mut ast::File, prefix: &str) {
        self.advance();
        let position = self.peek().pos;
        let name = self.qualified_name();
        if !self.eat_group_suffix() {
            self.error_at(position, format!("库名必须以 / 结尾，请写 lib {name}/"));
        }
        self.skip_newlines_and_comments();
        let library = keytree::qualified_name(prefix, &name);
        if library == "lib" {
            self.errors.push(Diagnostic {
                pos: position,
                message: format!(
                    "package name {library:?} expands to /lib/lib/ — consider a different name"
                ),
                info: true,
                warn: false,
                source: String::new(),
                src_file: String::new(),
                src_name: String::new(),
            });
        }
        self.expect(Kind::LBrace);
        let outer_flow = std::mem::take(&mut self.flow);
        let mut body: Vec<Stmt> = Vec::new();
        loop {
            let mut comments = self.collect_leading_comments();
            if self.peek().kind == Kind::RBrace || self.peek().kind == Kind::EOF {
                break;
            }
            if self.starts_library() {
                self.parse_lib_body(file, &library);
                continue;
            }
            if self.peek().kind == Kind::Ident && self.peek().value == "def" {
                self.parse_definition(file, &library, comments);
                continue;
            }
            for st in self.parse_stmt() {
                let cs = std::mem::take(&mut comments);
                body.push(attach_comments(st, cs));
            }
        }
        self.expect(Kind::RBrace);
        self.finish_flow(outer_flow);
        if !body.is_empty() {
            file.funcs.push(Func {
                declaration: None,
                architecture: ast::DEFAULT_ARCHITECTURE.to_owned(),
                comments: Vec::new(),
                sig: FuncSig {
                    name: "init".to_string(),
                    params: Vec::new(),
                    returns: Vec::new(),
                },
                body,
                pkg: library,
            });
        }
    }

    fn parse_architecture(&mut self, name: &str) -> String {
        let marker = self.next_statement_token(0);
        if marker.kind != Kind::Ident || marker.value != "on" {
            return ast::DEFAULT_ARCHITECTURE.to_owned();
        }
        self.skip_newlines_and_comments();
        self.advance();
        let start = self.peek();
        if start.kind != Kind::Ident {
            self.error_at(start.pos, format!("{name}: on 后需要完整的架构路径"));
            return String::new();
        }
        let architecture = self.qualified_name();
        let next = self.peek();
        let attached = next.kind == Kind::Comment && next.pos.col == start.pos.col + architecture.len() as i32;
        if attached || !matches!(next.kind, Kind::LBrace | Kind::Comment | Kind::Newline | Kind::EOF | Kind::RBrace) {
            self.error_at(start.pos, format!("{name}: on 后需要完整的架构路径"));
        } else if let Err(error) = check_architecture(&architecture) {
            self.error_at(start.pos, format!("{name}: on 后{error}"));
        }
        architecture
    }

    fn parse_signature(&mut self, name: String) -> FuncSig {
        let position = self.peek().pos;
        let mut names = std::collections::HashMap::new();
        let params = self.parse_parameters(&name, true, &mut names);
        self.expect(Kind::Arrow);
        self.skip_newlines();
        let returns = self.parse_parameters(&name, false, &mut names);
        let signature = FuncSig { name, params, returns };
        if let Err(error) = signature.check_bit_writes() {
            self.error_at(position, error.into());
        }
        signature
    }

    fn parse_definition(&mut self, file: &mut ast::File, package: &str, comments: Vec<String>) {
        let start = self.advance().pos;
        let position = self.peek().pos;
        let name = self.qualified_name();
        let leaf = symbol::rwkernel_instruction_basename(&name);
        if leaf == "_" || leaf.is_empty() {
            self.error_at(position, "定义名末段不能是 _".into());
        }
        let pkg = package.to_owned();
        let is_kernel = leaf.starts_with('_');
        if self.eat_group_suffix() {
            if is_kernel {
                self.error_at(position, format!("def {name}/ 同时使用 _ 前缀和 / 后缀，结构体名称末段不能以 _ 开头"));
            }
            self.skip_newlines_and_comments();
            let fields = self.parse_struct_fields(&name);
            file.structs.push(StructDecl { comments, name: format!("{name}/"), pkg, fields });
            return;
        }
        let next = self.peek();
        if matches!(next.kind, Kind::Assignment | Kind::Arrow) {
            self.error_at(next.pos, format!("类型定义写作 def {name} 父类型，不能使用 {}", next.value));
            self.advance();
            self.parse_type_raw();
            return;
        }
        if matches!(next.kind, Kind::Ident | Kind::LBrack) {
            let leaf_token = self.peek_at(-1);
            let parent = self.parse_type_raw();
            let last = self.peek_at(-1);
            if next.pos.col == leaf_token.pos.col + leaf_token.value.len() as i32 {
                self.error_at(next.pos, format!("类型定义写作 def {name} {parent}，名称和父类型之间需要空白"));
            }
            if last.pos.col + last.value.len() as i32 != next.pos.col + parent.len() as i32
                || !matches!(self.peek().kind, Kind::Newline | Kind::Comment | Kind::RBrace | Kind::EOF)
            {
                self.error_at(next.pos, format!("def {name} 只能指定一个完整的父类型"));
            }
            let qualified = super::keytree::qualified_name(package, &name);
            if is_kernel || super::langtype::named_element(&qualified).is_none() {
                self.error_at(position, format!("不能重新定义类型 {name}"));
            }
            file.types.push(ast::TypeDecl { comments, name, parent, pkg });
            return;
        }
        if self.peek().kind == Kind::LBrace {
            self.error_at(position, format!("结构体定义必须以 / 结尾，请写 def {name}/"));
            self.parse_struct_fields(&name);
            return;
        }
        if is_kernel {
            self.error_at(position, format!("def {name} 不能写在 .kv 文件中，读写码须由 rwkernellayout 从独立源码登记"));
            self.pos = self.tokens.len();
            return;
        }
        let sig = self.parse_signature(name);
        self.ptr_params = sig.params.iter().chain(&sig.returns)
            .filter(|parameter| parameter.fixed_path().is_none()).map(|parameter| parameter.name.clone()).collect();
        let architecture = self.parse_architecture(&sig.name);
        self.skip_newlines_and_comments();
        self.expect(Kind::LBrace);
        let outer_flow = std::mem::take(&mut self.flow);
        let body = self.parse_body();
        let end = self.expect(Kind::RBrace).pos;
        self.finish_flow(outer_flow);
        self.ptr_params.clear();
        file.funcs.push(Func { declaration: Some((start, end)), architecture, comments, sig, body, pkg });
    }

    fn named_type(&mut self, target: &str, position: Pos) -> bool {
        if super::langtype::named_element(target).is_none() { return false; }
        self.references.entry(target.to_owned()).or_insert(position);
        true
    }

    fn declaration_type(&mut self, pos: Pos, name: &str) -> String {
        if !self.eat(Kind::Colon) {
            return String::new();
        }
        let ty = self.parse_type();
        if ty.is_empty() {
            self.error_at(pos, format!("{name} 的声明缺少有效类型"));
        } else if !super::langtype::valid_langtype(&ty) && !self.named_type(ty.trim_start_matches('*'), pos) {
            self.error_at(pos, format!("{name} 的类型 {ty} 无效"));
        } else if ty.split('|').any(|part| super::langtype::is_xvaluegroup(part) != super::langtype::is_xvaluegroup(&ty)) {
            self.error_at(pos, format!("{name} 的声明不能混用普通值和 xvaluegroup"));
        } else {
            match (super::langtype::is_xvaluegroup(&ty), name.ends_with('/')) {
                (true, false) => self.error_at(pos, format!("xvaluegroup 定义或声明的名称必须以 / 结尾，请写 {name}/")),
                (false, true) => self.error_at(pos, format!("{name} 的类型 {ty} 不是 xvaluegroup，名称不能以 / 结尾")),
                _ => {}
            }
        }
        ty
    }

    fn field_name(&mut self) -> Token {
        let mut field = self.expect(Kind::Ident);
        if !valid_segment(&field) {
            self.error_at(field.pos, format!("字段名 {:?} 无效", field.value));
        }
        if self.eat(Kind::GroupSuffix) {
            field.value.push('/');
        }
        field
    }

    fn parse_struct_fields(&mut self, name: &str) -> Vec<Field> {
        self.expect(Kind::LBrace);
        let mut fields = Vec::new();
        let mut names = std::collections::HashSet::new();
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
            let field = self.field_name();
            let position = field.pos;
            let fname = field.value;
            if !names.insert(fname.clone()) {
                self.error_at(position, format!("def {name}/ 重复定义字段 {fname}"));
            }
            let ty = self.declaration_type(position, &fname);
            let mut default = None;
            if self.eat(Kind::Assignment) {
                let pos = self.peek().pos;
                default = self.parse_pratt(0);
                if default.is_none() {
                    self.error_at(pos, format!("字段 {fname} 缺少默认值"));
                }
                if default.as_ref().is_some_and(expr_is_scalar_lit) && !super::langtype::is_plain_kind(&ty)
                    && super::langtype::named_element(&ty).is_none() {
                    self.push_unknown_type("struct field", &fname, &ty, pos);
                }
            }
            fields.push(Field {
                body: Default::default(),
                name: fname,
                ty,
                default,
            });
        }
        self.expect(Kind::RBrace);
        fields
    }

    fn parse_type(&mut self) -> String {
        let position = self.peek().pos;
        let raw = self.parse_type_raw();
        if type_has_any(&raw) {
            self.error_at(position, "unknown type \"any\"，请声明具体类型".into());
            return String::new();
        }
        super::langtype::expand_struct_refs(&raw)
    }

    fn parse_type_raw(&mut self) -> String {
        let start = self.peek().pos.col;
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
                Kind::Literal if t.absolute_path() && depth == 0 && t.pos.col > start + sb.len() as i32 => return sb,
                Kind::Ident if t.value == "optional" && depth == 0 && !sb.is_empty() => return sb,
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
                Kind::PathSeparator | Kind::GroupSuffix => {
                    sb.push('/');
                    self.advance();
                }
                _ => return sb,
            }
        }
    }

    fn parse_parameters(
        &mut self,
        function: &str,
        reading: bool,
        names: &mut std::collections::HashMap<String, &'static str>,
    ) -> Vec<Param> {
        let kernel = symbol::rwkernel_instruction_has_prefix(function);
        let side = if reading { "read-params" } else { "write-params" };
        let mut parameters = Vec::new();
        self.expect(Kind::LParen);
        self.skip_newlines();
        if self.eat(Kind::RParen) {
            return parameters;
        }
        loop {
            self.skip_newlines();
            let optional = self.peek().kind == Kind::Ident && self.peek().value == "optional";
            if optional { self.advance(); }
            let marker = self.peek();
            let effect = crate::effects::Effect::parse(&marker.value);
            if let Some(effect) = effect {
                self.advance();
                if reading == effect.writes() {
                    self.error_at(marker.pos, format!("{function}: {} 不能用于{side}", marker.value));
                }
            }
            let repeated = self.peek();
            if repeated.value == "optional" || crate::effects::Effect::parse(&repeated.value).is_some() {
                self.error_at(repeated.pos, format!("重复或错序的参数修饰符 {}", repeated.value));
                break;
            }
            let start = self.peek();
            if !matches!(start.kind, Kind::Ident | Kind::Literal | Kind::LBrack) {
                self.error_at(start.pos, "参数必须声明类型".into());
                break;
            }
            if self.peek_at(1).kind == Kind::Colon {
                self.error_at(start.pos, "参数声明必须是 `*T #name` 或 `T #name`".into());
                break;
            }
            let index = start.absolute_path() && matches!(self.peek_at(1).kind, Kind::Comma | Kind::RParen | Kind::Newline);
            let declared = if index { "index".to_owned() } else { self.parse_type() };
            let target = declared.trim_start_matches(['*', '@']);
            let by_ref = &declared[..declared.len() - target.len()];
            let token = self.peek();
            let fixed = token.absolute_path();
            let (name, scope) = if fixed {
                self.advance();
                match super::ffi::binary_path(&token.value) {
                    Err(message) => self.error_at(token.pos, message),
                    Ok(bytes) => {
                        let path = super::ffi::pointer_text(&bytes);
                        if path != token.value { self.error_at(token.pos, format!("绝对路径请写成 {path}")); }
                    }
                }
                (token.value.as_str(), ast::PathScope::Value)
            } else if token.kind == Kind::Comment && token.value.starts_with('#') {
                self.advance();
                let nickname = &token.value[1..];
                match nickname.split_once('/') {
                    Some((base, "*")) if !base.is_empty() => (base, ast::PathScope::Children),
                    Some((base, "**")) if !base.is_empty() => (base, ast::PathScope::Tree),
                    Some(_) => {
                        self.error_at(token.pos, format!("参数名 {nickname} 只能以 /* 或 /** 声明子路径"));
                        break;
                    }
                    None => (nickname, ast::PathScope::Value),
                }
            } else {
                ("", ast::PathScope::Value)
            };
            let after = self.peek();
            if after.kind == Kind::Ident && (after.value == "optional" || crate::effects::Effect::parse(&after.value).is_some()) {
                self.advance();
                self.error_at(after.pos, format!("`{}` 写在参数类型之前", after.value));
            }
            self.skip_newlines();
            let value_type = target.strip_suffix("...").unwrap_or(target);
            let message = match (kernel, reading) {
                _ if !fixed && !name.is_empty() && !super::scanner::is_identifier(name) =>
                    Some("参数名必须是有效的 Unicode 标识符"),
                _ if fixed && (!by_ref.is_empty() || optional || target.ends_with("...")) =>
                    Some("固定路径必须直接绑定一个原键，不使用 *、optional 或变参"),
                _ if index && !name.ends_with('/') => Some("普通值的绝对路径前必须声明类型"),
                _ if fixed && value_type.split('|').any(|ty| super::langtype::is_xvaluegroup(ty) != name.ends_with('/')) =>
                    Some("绝对路径必须与类型的组后缀一致"),
                _ if value_type.is_empty() => Some("参数必须声明类型"),
                _ if target.split('|').skip(1).any(|member| member.starts_with('*')) =>
                    Some("`*` 作用于整个类型表达式，不能逐成员写"),
                (true, _) if !by_ref.is_empty() => Some("读写码参数直接声明目标值类型 T，不使用指针修饰"),
                (false, _) if !fixed && (!by_ref.starts_with('*') || name.is_empty()) => Some("普通函数参数必须写成 *T #nickname"),
                _ if value_type.split('|').any(|member| super::langtype::bit_width(member).is_some())
                    && by_ref.len() > 1 => Some("bit 约束只能用于单值读参"),
                _ if !index && !crate::langtype::valid_parameter_target(value_type)
                    && (kernel || !self.named_type(value_type, start.pos)) => Some("unknown type"),
                (false, _) if crate::langtype::has_union(value_type) => Some(if reading {
                    "rwfunc parameter must be a single type"
                } else {
                    "rwfunc return type must be a single type"
                }),
                (true, _) if scope != ast::PathScope::Value => Some("子路径范围只用于 rwfunc 参数"),
                _ if scope != ast::PathScope::Value && !super::lower::base_is_path_string(target) =>
                    Some("子路径参数需要字符路径类型"),
                (_, false) if target.ends_with("...") => Some("write-param cannot be variadic"),
                (_, true) if optional && target.ends_with("...") => Some("variadic reads already allow zero arguments"),
                (_, true) if target.ends_with("...") && self.peek().kind != Kind::RParen =>
                    Some("variadic param must be the last read-param"),
                _ => None,
            };
            if let Some(message) = message {
                self.error_at(start.pos, format!("{function}: {declared} {name}: {message}"));
            } else if let Some(previous) = names.get(name) {
                let error = if *previous == side {
                    format!("duplicate param {name:?} in {side}")
                } else {
                    format!("param {name:?} appears in both read-params and write-params")
                };
                self.error_at(token.pos, format!("{function}: {error}"));
            } else {
                if !name.is_empty() {
                    names.insert(name.to_owned(), side);
                }
                parameters.push(Param {
                    scope, name: name.to_owned(), ty: target.to_owned(), by_ref: by_ref.to_owned(), effect, optional,
                });
            }
            if !self.eat(Kind::Comma) {
                break;
            }
        }
        self.expect(Kind::RParen);
        parameters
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
                self.error_at(bad.pos, format!("unexpected token {} {:?} in block", bad.kind, bad.value));
            }
        }
        stmts
    }

    fn parse_stmt(&mut self) -> Vec<Stmt> {
        if self.peek_at(1).kind == Kind::Colon && self.next_statement_token(2).kind == Kind::LBrace {
            return vec![self.parse_block_label()];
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
        let var = self.expect(Kind::Ident).value;
        let separator = self.expect(Kind::Ident);
        if separator.value != "in" {
            self.error_at(separator.pos, "for 变量后必须是 in".into());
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

    fn check_sparse_usage(&mut self, e: &Expr, top_legal: bool) {
        if misplaced_group_literal(e, top_legal) {
            let t = self.peek();
            self.errors.push(Diagnostic {
                pos: t.pos,
                warn: false,
                info: false,
                message: "map literal {...} is only allowed as an assignment right-hand side (x = {...}) or a for-in source".to_string(),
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
        let pos = self.peek().pos;
        let (form, end) = self.instruction_form();
        let mut instructions = match form {
            Some(Kind::Colon) => {
                let slot = self.parse_write_slot();
                let kind = &slot.datatype;
                if super::langtype::is_xvaluegroup(kind) {
                    vec![slot.assign(ast::call("map/new", Vec::new()))]
                } else if kind.starts_with('[') && super::langtype::bit_width(kind).is_none() {
                    vec![slot.assign(ast::call("[]", Vec::new()))]
                } else {
                    self.error_at(pos, format!("{}:{kind} 缺少初值，请显式初始化", slot.name));
                    Vec::new()
                }
            }
            Some(Kind::Assignment) => {
                let slots = self.collect_write_list(false);
                self.expect(Kind::Assignment);
                let mut reads = self.parse_read_list();
                if reads.len() == 1 && slots.len() > 1 && reads[0].explicit_call() {
                    vec![self.bind_call(pos, reads.remove(0), slots, ast::WriteBinding::Assignment)]
                } else {
                    if reads.len() != slots.len() {
                        self.error_at(pos, format!("multi-assignment arity mismatch: {} reads vs {} writes", reads.len(), slots.len()));
                    }
                    slots.into_iter().zip(reads).map(|(slot, value)| slot.assign(value)).collect()
                }
            }
            Some(Kind::Arrow) => {
                let value = self.parse_pratt(0);
                let Some(call) = value.filter(Expr::explicit_call) else {
                    self.error_at(pos, "-> 只用于读写参调用，值赋值请写 目标 = 表达式".into());
                    self.pos = end;
                    return Vec::new();
                };
                self.expect(Kind::Arrow);
                self.skip_newlines();
                if self.peek().kind != Kind::LParen {
                    self.error_at(self.peek().pos, "写实参列表须加圆括号，请写 调用名(读实参) -> (写实参)".into());
                    self.pos = end;
                    return Vec::new();
                }
                let slots = self.collect_write_list(true);
                vec![self.bind_call(pos, call, slots, ast::WriteBinding::Arrow)]
            }
            _ => self.parse_pratt(0).map(|value| Instruction {
                expr: Some(value),
                ..Instruction::default()
            }).into_iter().collect(),
        };
        self.eat(Kind::Comment);
        if !matches!(self.peek().kind, Kind::RBrace | Kind::EOF) {
            self.expect(Kind::Newline);
        }
        for instruction in &mut instructions {
            instruction.pos = pos;
            self.check_write_type_match(instruction);
            let expression = instruction.expr.as_ref().unwrap();
            self.check_sparse_usage(expression, instruction.writes.len() == 1);
            if matches!(expression.op.trim_start_matches("/lib/"), "_goto" | "_branch") {
                self.flow.jumps.push((expression.clone(), pos));
            }
        }
        instructions
    }

    fn bind_call(&mut self, pos: Pos, call: Expr, slots: Vec<WriteSlot>, binding: ast::WriteBinding) -> Instruction {
        if slots.iter().any(|slot| !slot.indices.is_empty()) {
            self.error_at(pos, "写实参须绑定原键，数组元素请单独赋值".into());
        }
        let (writes, write_types) = slots.into_iter().map(|slot| (slot.name, slot.datatype)).unzip();
        Instruction { expr: Some(call), writes, write_types, binding, ..Instruction::default() }
    }

    fn parse_read_list(&mut self) -> Vec<Expr> {
        self.parse_expressions("缺少读表达式，未绑定的 optional 参数位须写 _")
    }

    fn parse_expressions(&mut self, missing: &str) -> Vec<Expr> {
        let mut reads = Vec::new();
        loop {
            let Some(value) = self.parse_pratt(0) else {
                self.error_at(self.peek().pos, missing.into());
                break;
            };
            reads.push(value);
            if !self.eat(Kind::Comma) {
                break;
            }
            self.skip_newlines();
        }
        reads
    }

    fn instruction_form(&self) -> (Option<Kind>, usize) {
        let mut depth = 0;
        let mut form = None;
        let mut end = self.pos;
        while let Some(token) = self.tokens.get(end) {
            match token.kind {
                Kind::Newline | Kind::RBrace if depth == 0 => break,
                Kind::EOF => break,
                Kind::LParen | Kind::LBrace | Kind::LBrack => depth += 1,
                Kind::RParen | Kind::RBrace | Kind::RBrack => depth -= 1,
                Kind::Arrow if depth == 0 => form = Some(Kind::Arrow),
                Kind::Colon if depth == 0 && form.is_none() => form = Some(Kind::Colon),
                Kind::Assignment if depth == 0 => form = Some(Kind::Assignment),
                _ => {}
            }
            end += 1;
        }
        (form, end)
    }

    fn parse_pratt(&mut self, min_prec: i32) -> Option<Expr> {
        let mut left = self.parse_primary_expr()?;
        loop {
            if self.peek().kind == Kind::PathSeparator {
                if let Some(name) = bare_ptr_param(self, &left) {
                    let part = if self.peek_at(1).kind == Kind::LBrack { "坐标" } else { "成员" };
                    self.error_at(self.peek().pos, format!("对指针类型的{part}访问必须显式解引用：写 (*{name})/…"));
                }
                if left.op == ast::DEREF_OP && left.args[0].val.ends_with('/') {
                    self.error_at(self.peek().pos, "组成员通过 (*p)/name 访问".into());
                }
                if left.is_leaf() && left.quote == 0 && !left.val.ends_with('/') {
                    left.val.push('/');
                }
                let mut args = vec![left];
                while self.eat(Kind::PathSeparator) {
                    let mut segment = self.member_segment()?;
                    if self.eat(Kind::GroupSuffix) {
                        segment.val.push('/');
                    }
                    args.push(segment);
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
                let indices = self.parse_subscript();
                let is_path = left.is_leaf() && left.val.starts_with('/');
                let mut args = vec![left];
                args.extend(indices);
                left = ast::call(
                    if is_path {
                        MEMBER_READ_OP
                    } else {
                        "ndarray/at"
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

    fn named_initializer_at(&self, index: isize) -> bool {
        let suffix = self.peek_at(index + 1).kind == Kind::GroupSuffix;
        let assignment = self.peek_at(index + 1 + suffix as isize);
        self.peek_at(index).kind == Kind::Ident && assignment.kind == Kind::Assignment
    }

    fn parse_group_literal(&mut self, prototype: Option<String>) -> Expr {
        self.expect(Kind::LBrace);
        self.skip_newlines_and_comments();
        let named = prototype.is_some() || self.named_initializer_at(0);
        let mut values = Vec::new();
        let mut names = std::collections::HashSet::new();
        loop {
            while matches!(self.peek().kind, Kind::Newline | Kind::Comma | Kind::Comment) {
                self.advance();
            }
            if matches!(self.peek().kind, Kind::RBrace | Kind::EOF) {
                break;
            }
            if named {
                let field = self.field_name();
                if !names.insert(field.value.clone()) {
                    self.error_at(field.pos, format!("重复初始化字段 {}", field.value));
                }
                if !self.eat(Kind::Assignment) {
                    self.error_at(self.peek().pos, format!("字段 {} 后必须写 =", field.value));
                    break;
                }
                values.push(ast::str_lit(&field.value));
            }
            let Some(value) = self.parse_pratt(0) else {
                self.error_at(self.peek().pos, "缺少成员值".into());
                break;
            };
            values.push(value);
        }
        self.expect(Kind::RBrace);
        if let Some(name) = prototype {
            values.insert(0, ast::str_lit(&name));
            ast::call("struct/new", values)
        } else {
            Expr { named_members: named, ..ast::call("map/new", values) }
        }
    }

    fn parse_primary_expr(&mut self) -> Option<Expr> {
        let t = self.peek();
        match t.kind {
            Kind::Arrow
            | Kind::Assignment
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
                    if neg.contains('.') {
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
            let arg = self.parse_pratt(UNARY_PREC)?;
            return Some(ast::call(&t.value, vec![arg]));
        }

        if t.value == "&" && t.kind == Kind::Ident {
            self.error_at(t.pos, "取栈变量的绝对路径请用 vthread/_abskey(stackvar)，& 仅用于按位与".into());
            self.advance();
            return None;
        }

        if t.kind == Kind::LBrack {
            self.advance();
            let mut elems = Vec::new();
            let mut fill = false;
            while self.peek().kind != Kind::RBrack && self.peek().kind != Kind::EOF {
                if self.eat(Kind::Comma) || self.eat(Kind::Newline) {
                    continue;
                }
                if self.peek().kind == Kind::Ident && self.peek().value == "..." {
                    self.advance();
                    self.skip_newlines();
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
                return Some(ast::call("[...]", elems));
            }
            if let Some(bad) = elems.iter().find(|e| e.is_leaf() && e.quote != 0) {
                self.errors.push(Diagnostic {
                    pos: t.pos,
                    warn: false,
                    info: false,
                    message: format!(
                        "ndarray [...] cannot hold variable-length string element {:?}; use a map {{...}} for string values",
                        bad.val
                    ),
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            }
            return Some(ast::call("[]", elems));
        }

        let mut end = 1;
        while self.peek_at(end).kind == Kind::PathSeparator && self.name_segment_at(end + 1) {
            end += 2;
        }
        if t.kind == Kind::Ident && self.peek_at(end).kind == Kind::LBrace {
            self.error_at(t.pos, "结构体原型名必须以 / 结尾".into());
        }
        if t.kind == Kind::Ident && self.peek_at(end + 1).kind == Kind::LBrace
            && (self.peek_at(end).kind == Kind::GroupSuffix
                || (self.peek_at(end).kind == Kind::PathSeparator
                    && (self.peek_at(end + 2).kind == Kind::RBrace || self.named_initializer_at(end + 2))))
        {
            let name = self.qualified_name();
            self.advance();
            if symbol::rwkernel_instruction_has_prefix(&name) {
                self.error_at(t.pos, format!("{name} 是读写码名称，不能作为结构体原型"));
            }
            return Some(self.parse_group_literal(Some(format!("{}/", keytree::lib_symbol(&name)))));
        }
        if t.kind == Kind::LBrace {
            return Some(self.parse_group_literal(None));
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
            self.skip_newlines();
            let args = if self.eat(Kind::RParen) {
                Vec::new()
            } else {
                let args = self.parse_read_list();
                self.skip_newlines();
                self.expect(Kind::RParen);
                args
            };
            if symbol::rwkernel_instruction_basename(&name) == "_" {
                self.error_at(self.peek().pos, "调用名末段不能是 _".into());
            }
            if self.peek().value == "on" {
                self.error_at(self.peek().pos, format!("{name}: 调用处不能声明 on 架构"));
                self.parse_architecture(&name);
            }
            if name == "xvalue/_setlangtype" {
                if !args.is_empty() {
                    self.error_at(t.pos, "xvalue/_setlangtype() 只在写侧指定局部键及新类型".into());
                }
                return Some(ast::call(ast::SET_LANGTYPE_OP, args));
            }
            if name == "vthread/_abskey" {
                let valid = matches!(args.as_slice(), [variable] if self.is_stack_variable(variable));
                if !valid {
                    self.error_at(t.pos, "vthread/_abskey 只接受一个当前栈帧的局部变量或其成员".into());
                }
                return Some(ast::call(ast::ABSOLUTE_STACK_KEY_OP, args));
            }
            if name == "isnullptr" {
                let valid = matches!(args.as_slice(), [parameter] if bare_ptr_param(self, parameter).is_some());
                if !valid {
                    self.error_at(self.peek().pos, "isnullptr 必须传入一个未解引用的指针形参名".into());
                }
                return Some(ast::call("isnullptr", args));
            }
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
                if v.contains('.') {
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
                | Kind::Assignment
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
        let mut name = t.value;
        if self.eat(Kind::GroupSuffix) {
            name.push('/');
        }
        Some(ast::leaf(&name))
    }


    fn dereferenced_base(&self) -> bool {
        self.peek().kind == Kind::LParen
            && self.peek_at(1).value == ast::DEREF_OP
            && self.peek_at(2).kind == Kind::Ident
            && self.peek_at(3).kind == Kind::RParen
            && matches!(self.peek_at(4).kind, Kind::PathSeparator | Kind::LBrack)
    }

    fn parse_subscript(&mut self) -> Vec<Expr> {
        self.expect(Kind::LBrack);
        let indices = self.parse_expressions("下标需要整数表达式");
        if !self.eat(Kind::RBrack) {
            self.error_at(self.peek().pos, "unterminated `[` in subscript".into());
        }
        indices
    }

    fn collect_write_list(&mut self, call: bool) -> Vec<WriteSlot> {
        let grouped = (call || !self.dereferenced_base()) && self.eat(Kind::LParen);
        if call {
            self.skip_newlines_and_comments();
            if self.peek().kind == Kind::RParen {
                self.error_at(self.peek().pos, "没有写参时直接调用，去掉 -> ()".into());
                self.advance();
                return Vec::new();
            }
        }
        let mut writes = Vec::new();
        loop {
            if grouped {
                self.skip_newlines_and_comments();
            }
            let token = self.peek();
            match token.kind {
                Kind::LParen if self.dereferenced_base() => {}
                Kind::Ident if self.peek_at(1).kind == Kind::LParen => {
                    self.error_at(token.pos, "function call in write slot".to_string());
                    break;
                }
                Kind::Ident | Kind::Literal => {}
                _ => {
                    self.error_at(token.pos, "缺少写参，未绑定的 optional 参数位须写 _".into());
                    break;
                }
            }
            writes.push(self.parse_write_slot());
            if !self.eat(Kind::Comma) {
                break;
            }
        }
        if grouped {
            self.skip_newlines_and_comments();
            self.expect(Kind::RParen);
        }
        writes
    }

    fn is_stack_variable(&self, expression: &Expr) -> bool {
        let root = match expression.op.as_str() {
            MEMBER_READ_OP => &expression.args[0],
            "" => expression,
            _ => return false,
        };
        root.is_leaf() && root.quote == 0 && root.lit == ast::LitKind::LitNone
            && !root.val.starts_with('/')
            && !matches!(root.val.as_str(), "_" | "None" | "true" | "false")
            && !self.ptr_params.iter().any(|name| name == root.val.trim_end_matches('/'))
    }

    fn check_deref_operand(&mut self, arg: &Expr, pos: Pos) {
        if arg.is_leaf() && arg.quote != 0 {
            self.error_at(pos, "`*` 解引用要求 Ptr 槽（名字），不能作用于字符串字面量".into());
        }
    }


    fn member_segment(&mut self) -> Option<Expr> {
        if self.eat(Kind::LBrack) {
            let mut coordinate = String::from("[");
            loop {
                let negative = self.peek().value == "-";
                if negative {
                    self.advance();
                    coordinate.push('-');
                }
                let item = self.advance();
                let number = item.kind == Kind::Literal && item.quote == 0 && item.value.starts_with(|c: char| c.is_ascii_digit());
                let boolean = !negative && item.kind == Kind::Ident && matches!(item.value.as_str(), "true" | "false");
                if !number && !boolean {
                    self.error_at(item.pos, "expected a number or boolean in an array key".to_string());
                    return None;
                }
                coordinate.push_str(&item.value);
                if !self.eat(Kind::Comma) { break; }
                coordinate.push(',');
            }
            self.expect(Kind::RBrack);
            coordinate.push(']');
            return Some(ast::str_lit(&coordinate));
        }
        let dynamic = self.eat(Kind::LBrace);
        let mut segment = self.advance();
        if segment.kind == Kind::Ident {
            let operator = symbol::lookup(&segment.value).word;
            let next = self.peek();
            if operator == "sub" && next.kind == Kind::Literal && next.quote == 0
                && next.value.starts_with(|c: char| c.is_ascii_digit())
            {
                segment = self.advance();
                segment.value.insert(0, '-');
            } else if dynamic && operator == "pointer" && next.kind == Kind::Ident
                && symbol::lookup(&next.value).word.is_empty()
            {
                segment = self.advance();
                segment.value.insert(0, '*');
            }
        }
        if dynamic {
            self.expect(Kind::RBrace);
        }
        if !valid_segment(&segment) {
            self.error_at(segment.pos, "expected a single path segment or {key}".to_string());
            return None;
        }
        Some(if dynamic && segment.kind == Kind::Ident {
            ast::leaf(&segment.value)
        } else {
            ast::str_lit(&segment.value)
        })
    }

    fn parse_write_slot(&mut self) -> WriteSlot {
        let token = self.advance();
        let mut name = match token.kind {
            Kind::LParen => {
                self.advance();
                let pointer = self.advance().value;
                self.expect(Kind::RParen);
                if self.peek().kind == Kind::LBrack { format!("*{pointer}") } else { format!("(*{pointer})") }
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
                _ => format!("写指针形参必须显式解引用，请写 *{name} = 表达式"),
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
        let indices = if self.peek().kind == Kind::LBrack { self.parse_subscript() } else { Vec::new() };
        if self.eat(Kind::GroupSuffix) {
            name.push('/');
        }
        let datatype = self.declaration_type(token.pos, &name);
        if !indices.is_empty() && (!datatype.is_empty() || name.ends_with('/')) {
            self.error_at(token.pos, "数组下标用于写入已有元素，不能声明新键".into());
        }
        WriteSlot { name, datatype, indices }
    }

    fn check_write_type_match(&mut self, inst: &Instruction) {
        let e = match &inst.expr {
            Some(e) => e,
            None => return,
        };
        let expr_is_array = e.is_array_literal();
        if e.op == "[...]" {
            let target = inst.write_types.first().map(String::as_str).unwrap_or_default();
            if !is_fixed_dim_array(target) {
                self.error_at(inst.pos, format!("fill array [v...] needs a fixed-length array type, got {target:?}"));
                return;
            }
        }
        let scalar_lit = expr_is_scalar_lit(e);

        for (j, wt) in inst.write_types.iter().enumerate() {
            if wt.is_empty() {
                continue;
            }
            let name = inst.writes.get(j).cloned().unwrap_or_default();
            if !is_array_langtype(wt) && expr_is_array {
                self.errors.push(Diagnostic {
                    pos: inst.pos,
                    message: format!("write {name:?} declared scalar {wt} but assigned an array literal — use []{wt} instead"),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            } else if is_array_langtype(wt) && scalar_lit {
                self.errors.push(Diagnostic {
                    pos: inst.pos,
                    message: format!("write {name:?} declared {wt} but assigned a scalar literal"),
                    warn: false,
                    info: false,
                    source: String::new(),
                    src_file: String::new(),
                    src_name: String::new(),
                });
            } else if !write_type_ok(wt, scalar_lit, expr_is_array) {
                self.push_unknown_type("write", &name, wt, inst.pos);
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

fn misplaced_group_literal(expression: &Expr, has_destination: bool) -> bool {
    if expression.op == "map/new" && !has_destination {
        return true;
    }
    let named_fields = expression.named_members || expression.is_struct_literal();
    expression.args.iter().any(|value| misplaced_group_literal(value, named_fields))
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
    if super::langtype::named_element(wt).is_some() {
        true
    } else if scalar_lit {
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
