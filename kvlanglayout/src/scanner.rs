use std::fmt;

use super::symbol;

pub(crate) fn is_function_number(name: &str) -> bool {
    !name.is_empty() && !name.starts_with('0') && name.bytes().all(|byte| byte.is_ascii_digit())
}

pub fn is_identifier(name: &str) -> bool {
    let mut characters = name.chars();
    characters.next().is_some_and(|first| first == '_' || unicode_ident::is_xid_start(first))
        && characters.all(unicode_ident::is_xid_continue)
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Pos {
    pub line: i32,
    pub col: i32,
}

#[derive(Clone, Debug)]
pub struct Diagnostic {
    pub pos: Pos,
    pub message: String,
    pub warn: bool,
    pub info: bool,
    pub source: String,
    pub src_file: String,
    pub src_name: String,
}

impl Diagnostic {
    pub fn string(&self) -> String {
        let kind = if self.info {
            "info"
        } else if self.warn {
            "warn"
        } else {
            "error"
        };
        let src = if self.src_name.is_empty() {
            self.src_file.as_str()
        } else {
            self.src_name.as_str()
        };
        if !src.is_empty() {
            format!(
                "{kind}: {src}:{}:{}: {}",
                self.pos.line, self.pos.col, self.message
            )
        } else {
            format!(
                "{kind}: {}:{}: {}",
                self.pos.line, self.pos.col, self.message
            )
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Ident,
    Literal,
    Arrow,
    Assignment,
    LParen,
    RParen,
    Comma,
    LBrace,
    RBrace,
    LBrack,
    RBrack,
    PathSeparator,
    GroupSuffix,
    Colon,
    Return,
    If,
    Else,
    For,
    While,
    Break,
    Continue,
    Newline,
    Comment,
    EOF,
}

impl Kind {
    pub fn to_str(self) -> &'static str {
        match self {
            Kind::Ident => "IDENT",
            Kind::Literal => "LITERAL",
            Kind::Arrow => "->",
            Kind::Assignment => "=",
            Kind::LParen => "LPAREN",
            Kind::RParen => "RPAREN",
            Kind::Comma => "COMMA",
            Kind::LBrace => "LBRACE",
            Kind::RBrace => "RBRACE",
            Kind::LBrack => "LBRACK",
            Kind::RBrack => "RBRACK",
            Kind::PathSeparator => "PATH_SEPARATOR",
            Kind::GroupSuffix => "GROUP_SUFFIX",
            Kind::Colon => "COLON",
            Kind::Return => "RETURN",
            Kind::If => "IF",
            Kind::Else => "ELSE",
            Kind::For => "FOR",
            Kind::While => "WHILE",
            Kind::Break => "BREAK",
            Kind::Continue => "CONTINUE",
            Kind::Newline => "NEWLINE",
            Kind::Comment => "COMMENT",
            Kind::EOF => "EOF",
        }
    }
}

impl fmt::Display for Kind {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.to_str())
    }
}

#[derive(Clone)]
pub struct Token {
    pub kind: Kind,
    pub value: String,
    pub pos: Pos,
    pub quote: u8,
}

impl Token {
    pub fn absolute_path(&self) -> bool {
        self.kind == Kind::Literal && self.quote == 0 && self.value.starts_with('/')
    }

    pub fn eof(pos: Pos) -> Token {
        Token {
            kind: Kind::EOF,
            value: String::new(),
            pos,
            quote: 0,
        }
    }
}

fn keyword(s: &str) -> Option<Kind> {
    Some(match s {
        "return" => Kind::Return,
        "if" => Kind::If,
        "else" => Kind::Else,
        "for" => Kind::For,
        "while" => Kind::While,
        "break" => Kind::Break,
        "continue" => Kind::Continue,
        _ => return None,
    })
}

fn single_char_token(c: u8) -> Option<Kind> {
    Some(match c {
        b'(' => Kind::LParen,
        b')' => Kind::RParen,
        b',' => Kind::Comma,
        b'{' => Kind::LBrace,
        b'}' => Kind::RBrace,
        b'[' => Kind::LBrack,
        b']' => Kind::RBrack,
        b':' => Kind::Colon,
        b'=' => Kind::Assignment,
        _ if symbol::scanner_one_char_ops().contains(&c) => Kind::Ident,
        _ => return None,
    })
}

fn escaped_byte(c: u8) -> u8 {
    match c {
        b'n' => b'\n',
        b't' => b'\t',
        b'r' => b'\r',
        b'v' => 0x0b,
        b'f' => 0x0c,
        b'0' => 0,
        other => other,
    }
}

fn scan_quoted(src: &[u8], mut i: usize, quote: u8) -> (String, usize, bool) {
    i += 1;
    let mut b: Vec<u8> = Vec::new();
    while i < src.len() {
        let c = src[i];
        if c == b'\\' {
            i += 1;
            if i < src.len() {
                b.push(escaped_byte(src[i]));
                i += 1;
            }
            continue;
        }
        if c == quote {
            return (String::from_utf8_lossy(&b).into_owned(), i + 1, true);
        }
        b.push(c);
        i += 1;
    }
    (String::from_utf8_lossy(&b).into_owned(), src.len(), false)
}

fn scan_raw(src: &[u8], i: usize) -> (String, usize, bool, bool) {
    let mut j = i + 1;
    let mut hashes = 0usize;
    while j < src.len() && src[j] == b'#' {
        hashes += 1;
        j += 1;
    }
    if j >= src.len() || src[j] != b'"' {
        return (String::new(), i, false, false);
    }
    let content_start = j + 1;
    let mut k = content_start;
    while k < src.len() {
        if src[k] == b'"' {
            let mut h = 0;
            while h < hashes && k + 1 + h < src.len() && src[k + 1 + h] == b'#' {
                h += 1;
            }
            if h == hashes {
                let val = String::from_utf8_lossy(&src[content_start..k]).into_owned();
                return (val, k + 1 + hashes, true, true);
            }
        }
        k += 1;
    }
    (
        String::from_utf8_lossy(&src[content_start..]).into_owned(),
        src.len(),
        true,
        false,
    )
}

fn scan_block_comment(src: &[u8], i: usize) -> (String, usize, bool) {
    let mut j = i + 2;
    let mut depth = 1usize;
    while j < src.len() && depth > 0 {
        if j + 1 < src.len() && src[j] == b'/' && src[j + 1] == b'*' {
            depth += 1;
            j += 2;
            continue;
        }
        if j + 1 < src.len() && src[j] == b'*' && src[j + 1] == b'/' {
            depth -= 1;
            j += 2;
            continue;
        }
        j += 1;
    }
    (
        String::from_utf8_lossy(&src[i..j]).into_owned(),
        j,
        depth == 0,
    )
}

fn advance_line_count(
    src: &[u8],
    start: usize,
    end: usize,
    line: &mut i32,
    line_start: &mut usize,
) {
    for k in start..end {
        if src[k] == b'\n' {
            *line += 1;
            *line_start = k + 1;
        }
    }
}

pub(crate) fn is_token_delim_at(src: &[u8], i: usize) -> bool {
    is_ascii_token_delim(src[i])
}

pub(crate) fn has_token_delim(s: &str) -> bool {
    let b = s.as_bytes();
    (0..b.len()).any(|i| is_token_delim_at(b, i))
}

fn is_ascii_token_delim(c: u8) -> bool {
    matches!(
        c,
        b' ' | b'\t'
            | b'\n'
            | b'\r'
            | b'/'
            | b';'
            | b','
            | b')'
            | b'('
            | b'{'
            | b'}'
            | b'['
            | b']'
            | b'+'
            | b'-'
            | b'*'
            | b'%'
            | b'!'
            | b'='
            | b'<'
            | b'>'
            | b'&'
            | b'|'
            | b'^'
            | b':'
    )
}

fn starts_absolute_path(rest: &[u8]) -> bool {
    let Some(&first) = rest.first() else { return true };
    first.is_ascii_alphanumeric() || matches!(first, b'_' | b'@' | b'%' | b'.') || first >= 0x80
        || rest.iter().find(|byte| !byte.is_ascii_whitespace()).is_none_or(|byte| matches!(byte, b',' | b')' | b'='))
}

fn absolute_segment_end(source: &[u8], mut offset: usize) -> usize {
    if source.get(offset) == Some(&b'@') {
        offset += 1;
        let mut elements = 1;
        if source.get(offset) == Some(&b'[') {
            offset += 1;
            let start = offset;
            while source.get(offset).is_some_and(u8::is_ascii_digit) { offset += 1; }
            if source.get(offset) != Some(&b']') { return offset; }
            let Ok(count) = std::str::from_utf8(&source[start..offset]).unwrap().parse::<u8>() else { return offset };
            elements = count;
            offset += 1;
        }
        while source.get(offset).is_some_and(|c| c.is_ascii_alphanumeric() || *c == b'.') { offset += 1; }
        for element in 0..elements {
            let separator = if element == 0 { b':' } else { b',' };
            if source.get(offset) != Some(&separator) { break; }
            offset += 1;
            if source.get(offset) == Some(&b'-') { offset += 1; }
            while source.get(offset).is_some_and(u8::is_ascii_alphanumeric) { offset += 1; }
        }
        return offset;
    }
    while offset < source.len() && (!is_token_delim_at(source, offset)
        || (source[offset] == b'%' && source.get(offset + 1..offset + 3).is_some_and(|pair| pair.iter().all(u8::is_ascii_hexdigit)))) {
        offset += 1;
    }
    offset
}

pub fn scan(src: &str) -> Vec<Token> {
    scan_with_diags(src).0
}

fn lex_error(pos: Pos, message: &str) -> Diagnostic {
    Diagnostic {
        pos,
        message: message.to_string(),
        warn: false,
        info: false,
        source: String::new(),
        src_file: String::new(),
        src_name: String::new(),
    }
}

pub fn scan_with_diags(src: &str) -> (Vec<Token>, Vec<Diagnostic>) {
    let src = src.as_bytes();
    let mut diags: Vec<Diagnostic> = Vec::new();
    let mut tokens: Vec<Token> = Vec::new();
    let mut i = 0usize;
    let mut line = 1i32;
    let mut line_start = 0usize;
    let mut prev_newline = true;

    let pos = |i: usize, line: i32, line_start: usize| Pos {
        line,
        col: (i - line_start) as i32 + 1,
    };

    while i < src.len() {
        let c = src[i];

        if c == b'\n' {
            if !prev_newline && !tokens.is_empty() {
                tokens.push(Token {
                    kind: Kind::Newline,
                    value: "\n".to_string(),
                    pos: pos(i, line, line_start),
                    quote: 0,
                });
                prev_newline = true;
            }
            i += 1;
            line += 1;
            line_start = i;
            continue;
        }
        if c == b'\r' {
            i += 1;
            continue;
        }
        if c == b' ' || c == b'\t' {
            i += 1;
            continue;
        }
        if c == b';' {
            if !prev_newline && !tokens.is_empty() {
                tokens.push(Token {
                    kind: Kind::Newline,
                    value: ";".to_string(),
                    pos: pos(i, line, line_start),
                    quote: 0,
                });
                prev_newline = true;
            }
            i += 1;
            continue;
        }
        prev_newline = false;
        let p = pos(i, line, line_start);

        if c == b'r' {
            let (val, next, ok, closed) = scan_raw(src, i);
            if ok {
                if !closed {
                    diags.push(lex_error(
                        p,
                        "unterminated raw string literal (missing closing `\"#…`)",
                    ));
                }
                tokens.push(Token {
                    kind: Kind::Literal,
                    value: val,
                    pos: p,
                    quote: b'r',
                });
                advance_line_count(src, i, next, &mut line, &mut line_start);
                i = next;
                continue;
            }
        }

        if c == b'\'' || c == b'"' {
            let (val, next, closed) = scan_quoted(src, i, c);
            if !closed {
                diags.push(lex_error(p, "unterminated string literal"));
            }
            let quote = c;
            tokens.push(Token {
                kind: Kind::Literal,
                value: val,
                pos: p,
                quote,
            });
            advance_line_count(src, i, next, &mut line, &mut line_start);
            i = next;
            continue;
        }

        if let Some(pair) = src.get(i..i + 2) {
            let kind = match pair {
                b"->" => Some(Kind::Arrow),
                _ if symbol::scanner_two_char_ops().iter().any(|op| op.as_bytes() == pair) => Some(Kind::Ident),
                _ => None,
            };
            if let Some(kind) = kind {
                tokens.push(Token {
                    kind,
                    value: String::from_utf8_lossy(pair).into_owned(),
                    pos: p,
                    quote: 0,
                });
                i += 2;
                continue;
            }
        }

        if c == b'#' {
            let start = i;
            i += 1;
            while i < src.len() && !is_token_delim_at(src, i) {
                i += 1;
            }
            if src[i..].starts_with(b"/*") {
                i += 2;
                while src.get(i) == Some(&b'*') {
                    i += 1;
                }
            }
            if i == start + 1 {
                diags.push(lex_error(
                    p,
                    "空注释：`#` 后必须紧跟一个词（如 `#acc`）；`#` 与注释体之间不能有空白",
                ));
            }
            tokens.push(Token {
                kind: Kind::Comment,
                value: String::from_utf8_lossy(&src[start..i]).into_owned(),
                pos: p,
                quote: 0,
            });
            continue;
        }

        if c == b'/' {
            if i + 1 < src.len() && src[i + 1] == b'/' {
                let start = i;
                while i < src.len() && src[i] != b'\n' {
                    i += 1;
                }
                tokens.push(Token {
                    kind: Kind::Comment,
                    value: String::from_utf8_lossy(&src[start..i]).into_owned(),
                    pos: p,
                    quote: 0,
                });
                continue;
            }
            if i + 1 < src.len() && src[i + 1] == b'*' {
                let (val, next, closed) = scan_block_comment(src, i);
                if !closed {
                    diags.push(lex_error(p, "unterminated block comment (missing `*/`)"));
                }
                tokens.push(Token {
                    kind: Kind::Comment,
                    value: val,
                    pos: p,
                    quote: 0,
                });
                advance_line_count(src, i, next, &mut line, &mut line_start);
                i = next;
                continue;
            }
            let attached = i > 0 && !src[i - 1].is_ascii_whitespace();
            let adjacent = attached && src.get(i + 1).is_some_and(|c| !c.is_ascii_whitespace());
            let suffix = attached && tokens.last().is_some_and(|token| match token.kind {
                Kind::Ident => !symbol::lookup(&token.value).unary,
                Kind::Literal => token.quote == b'"' || token.value.starts_with('/')
                    || matches!(tokens.as_slice(), [.., separator, _] if separator.kind == Kind::PathSeparator)
                    || matches!(tokens.as_slice(), [.., separator, sign, _] if separator.kind == Kind::PathSeparator && sign.value == "-"),
                Kind::RParen | Kind::RBrace | Kind::RBrack => true,
                _ => false,
            });
            let start = i;
            i += 1;
            let kind = if suffix && (!adjacent || matches!(src.get(i), Some(b':' | b',' | b')' | b']' | b'}' | b';' | b'=' | b'|'))) {
                Kind::GroupSuffix
            } else if suffix {
                Kind::PathSeparator
            } else if starts_absolute_path(&src[i..])
                && (!adjacent || !src[start - 1].is_ascii_digit()) {
                i = absolute_segment_end(src, i);
                while src.get(i) == Some(&b'/') && !matches!(src.get(i + 1), Some(b'{' | b'[' | b'/' | b'*')) {
                    i += 1;
                    i = absolute_segment_end(src, i);
                }
                Kind::Literal
            } else {
                Kind::Ident
            };
            tokens.push(Token {
                kind,
                value: String::from_utf8_lossy(&src[start..i]).into_owned(),
                pos: p,
                quote: 0,
            });
            continue;
        }

        if let Some(k) = single_char_token(c) {
            tokens.push(Token {
                kind: k,
                value: (c as char).to_string(),
                pos: p,
                quote: 0,
            });
            i += 1;
            continue;
        }

        if let Some(op) = symbol::unicode_ops()
            .iter()
            .find(|op| src[i..].starts_with(op.as_bytes()))
        {
            tokens.push(Token {
                kind: Kind::Ident,
                value: op.clone(),
                pos: p,
                quote: 0,
            });
            i += op.len();
            continue;
        }

        if c.is_ascii_digit() {
            let start = i;
            while i < src.len() && src[i].is_ascii_digit() {
                i += 1;
            }
            let decimal = i < src.len() && src[i] == b'.' && src.get(i + 1) != Some(&b'.');
            if decimal {
                i += 1;
                while i < src.len() && src[i].is_ascii_digit() {
                    i += 1;
                }
            }
            if i < src.len() && (src[i] == b'e' || src[i] == b'E') {
                if !decimal {
                    diags.push(lex_error(p, "TypeError: 浮点字面量必须带小数点，请在指数前写小数部分"));
                }
                i += 1;
                if i < src.len() && (src[i] == b'+' || src[i] == b'-') {
                    i += 1;
                }
                while i < src.len() && src[i].is_ascii_digit() {
                    i += 1;
                }
            }
            tokens.push(Token {
                kind: Kind::Literal,
                value: String::from_utf8_lossy(&src[start..i]).into_owned(),
                pos: p,
                quote: 0,
            });
            continue;
        }

        let start = i;
        while i < src.len() && !is_token_delim_at(src, i) {
            i += 1;
        }
        if i == start {
            i += 1;
            continue;
        }
        let word = String::from_utf8_lossy(&src[start..i]).into_owned();
        if let Some(k) = keyword(&word).filter(|_| !tokens.last().is_some_and(|t| t.kind == Kind::PathSeparator)) {
            tokens.push(Token {
                kind: k,
                value: word,
                pos: p,
                quote: 0,
            });
        } else {
            tokens.push(Token {
                kind: Kind::Ident,
                value: word,
                pos: p,
                quote: 0,
            });
        }
    }

    for token in &tokens {
        if token.quote == 0 && token.kind != Kind::Comment && token.value.contains('\u{b7}') {
            diags.push(lex_error(token.pos, "invalid path separator, use /"));
        }
    }
    tokens.push(Token::eof(pos(i, line, line_start)));
    (tokens, diags)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn whitespace_escapes_are_control_characters() {
        assert_eq!(scan(r#""\t\n\v\f\r""#)[0].value.as_bytes(), &[9, 10, 11, 12, 13]);
    }

    fn toks(src: &str) -> Vec<String> {
        scan(src)
            .into_iter()
            .filter(|t| t.kind != Kind::EOF)
            .map(|t| {
                let k = match t.kind {
                    Kind::Ident => "I",
                    Kind::PathSeparator => "D",
                    _ => "?",
                };
                format!("{k}:{}", t.value)
            })
            .collect()
    }

    #[test]
    fn dbg_deref_paren_tokens() {
        eprintln!("TOKENS {:?}", toks("(*r)[*i]"));
    }

    #[test]
    fn path_segments_and_division() {
        assert_eq!(toks("温度°C"), vec!["I:温度°C"]);
        assert_eq!(toks("µs"), vec!["I:µs"]);
        assert_eq!(toks("a/b"), vec!["I:a", "D:/", "I:b"]);
        assert_eq!(toks("a/{k}"), vec!["I:a", "D:/", "?:{", "I:k", "?:}"]);
        assert_eq!(toks("a / b"), vec!["I:a", "I:/", "I:b"]);
        assert_eq!(toks("1/2"), vec!["?:1", "I:/", "?:2"]);
        assert!(scan("/")[0].kind == Kind::Literal);
        assert_eq!(toks("(/ , /@int64:65, /table/@[2]int32:1,-2)"),
                   vec!["?:(", "?:/", "?:,", "?:/@int64:65", "?:,", "?:/table/@[2]int32:1,-2", "?:)"]);
        assert_eq!(toks("/lib/数学/相加"), vec!["?:/lib/数学/相加"]);
        assert!(!has_token_delim("点°"));
        assert!(has_token_delim("a/b"));
    }

    #[test]
    fn hash_starts_inline_comment_ending_at_delimiter() {
        let cs = |src: &str| -> Vec<String> {
            scan(src)
                .into_iter()
                .filter(|t| t.kind == Kind::Comment)
                .map(|t| t.value)
                .collect()
        };
        assert_eq!(cs("(*int64 #acc)"), vec!["#acc"]);
        assert_eq!(
            toks("f(*int64 #delta) -> ()"),
            vec!["I:f", "?:(", "I:*", "I:int64", "?:#delta", "?:)", "?:->", "?:(", "?:)"]
        );
        assert_eq!(cs("#acc\nx = 1\n"), vec!["#acc"]);
        assert_eq!(cs("# trailing note\n"), vec!["#"]);
        assert_eq!(cs("println(\"guess #\", n)"), Vec::<String>::new());
        assert_eq!(cs("x = r#\"a # b\"#"), Vec::<String>::new());
        assert_eq!(cs("x = r####\"a # b\"# c\"####"), Vec::<String>::new());
        assert_eq!(cs("// # one\nx = 1\n"), vec!["// # one"]);
        assert_eq!(
            cs("/* # one\n # two */ x = 1\n"),
            vec!["/* # one\n # two */"]
        );
    }

    #[test]
    fn unterminated_literals_are_errors() {
        for (src, want) in [
            ("x = \"abc\nprintln(x)\n", "unterminated string literal"),
            ("x = 'abc\n", "unterminated string literal"),
            ("x = r#\"abc\"\n", "unterminated raw string literal"),
            ("/* never closed\nx = 1\n", "unterminated block comment"),
            (
                "/* a /* nested */ still open\n",
                "unterminated block comment",
            ),
        ] {
            let (_, d) = scan_with_diags(src);
            assert_eq!(d.len(), 1, "{src:?}");
            assert!(!d[0].warn && !d[0].info, "{src:?} must be error-level");
            assert!(d[0].message.starts_with(want), "{src:?}: {}", d[0].message);
            assert_eq!((d[0].pos.line, d[0].pos.col > 0), (1, true), "{src:?}");
        }
        for src in [
            "x = \"a\\\"b\"\n",
            "x = r#\"a\"b\"#\n",
            "/* a /* b */ c */\nx = 1\n",
        ] {
            assert!(scan_with_diags(src).1.is_empty(), "{src:?}");
        }
    }
}
