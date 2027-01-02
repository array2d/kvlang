import "./highlight.css";

const identifier = /[\p{L}_][\p{L}\p{M}\p{N}_]*/u.source;
const qualifiedName = identifier + /(?:\/[\p{L}\p{M}\p{N}_]+)*/u.source;
const patterns = {
  line: /\/\/[^\n]*/.source,
  block: /\/\*/.source,
  raw: /r#*"/.source,
  string: /"(?:\\.|[^"\\])*"/.source,
  nickname: /#[\p{L}\p{M}\p{N}_]+(?:\/\*{1,2})?/u.source,
  group: [/'[^'\n]+'/.source, qualifiedName + /\/(?=[\s,):;|={}]|$)/.source].join("|"),
  path: /\/[\p{L}\p{M}\p{N}_.-]+(?:\/[\p{L}\p{M}\p{N}_.-]+)*(?:\/\[[\d,-]+\]|\/(?![/*]))?/u.source,
  type: /\[\d*\]bit\b|(?:\[[\d,+?*.]*\])?(?:u?int(?:8|16|32|64)|float\d+\/e\d+m\d+|float(?:16|32|64)|bfloat16|bool|char\/(?:ascii|utf8|utf32))(?![\p{L}\p{M}\p{N}_/])/u.source,
  name: qualifiedName + /|[1-9]\d*(?=\s*\()/.source,
  number: /0[xX][a-f\dA-F]+|\d+(?:\.\d+)?(?:[eE][+-]?\d+)?/.source,
  operator: /->|[-+*/%=!<>&|×÷≤≥≠√]/.source,
};
const token = new RegExp(Object.entries(patterns).map(([kind, pattern]) => `(?<${kind}>${pattern})`).join("|"), "gu");
const keywords = new Set(["def", "lib", "on", "optional", "if", "else", "while", "for", "in", "return", "break", "continue"]);

function escapeHtml(text: string): string {
  return text.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
}

function blockEnd(source: string, start: number): number {
  const markers = /\/\*|\*\//g;
  markers.lastIndex = start;
  let depth = 1;
  for (let match; (match = markers.exec(source)); ) {
    depth += match[0] === "/*" ? 1 : -1;
    if (!depth) return markers.lastIndex;
  }
  return source.length;
}

function nameKind(name: string, previous: string, following: string): string {
  if (previous === "on") return "path";
  if (keywords.has(name) || (/^(?:[rR][wW]?|[wW])$/.test(name) && /^\s+(?!in\b)[\p{L}_*'\[\/]/u.test(following))) return "keyword";
  if (name === "true" || name === "false" || name === "None" || name === "_") return "literal";
  if (previous === "rwkernel") return "kernel";
  if (/^\s*\(/.test(following)) {
    if (/(^|\/)_[^/]+$/.test(name)) return "kernel";
    return previous === "def" ? "function" : "call";
  }
  if (previous === "def") return "type";
  if (previous === "rwfunc") return "call";
  if (name === "map" || name === "struct") return "group";
  return "variable";
}

export function highlightKv(source: string, numbered = false): string {
  let output = "";
  let previous = "";
  let position = 0;
  token.lastIndex = 0;
  for (let match; (match = token.exec(source)); ) {
    output += escapeHtml(source.slice(position, match.index));
    const groups = match.groups!;
    let kind = Object.keys(groups).find(key => groups[key] !== undefined)!;
    if (groups.block) token.lastIndex = blockEnd(source, token.lastIndex);
    if (groups.block || groups.line) kind = "comment";
    if (groups.raw) {
      const delimiter = '"' + match[0].slice(1, -1);
      const end = source.indexOf(delimiter, token.lastIndex);
      token.lastIndex = end < 0 ? source.length : end + delimiter.length;
      kind = "string";
    }
    if (groups.name) kind = nameKind(groups.name, previous, source.slice(token.lastIndex));
    if (groups.group && previous === "lib") kind = "path";
    previous = groups.name ?? "";
    position = token.lastIndex;
    const text = escapeHtml(source.slice(match.index, position));
    const start = `<span class="tok-${kind}">`;
    output += kind ? start + (numbered ? text.split("\n").join("</span>\n" + start) : text) + "</span>" : text;
  }
  output += escapeHtml(source.slice(position));
  if (numbered) output = output.split("\n").map((line, index) => {
    const indent = line.match(/^[ \t]*/)![0].replace(/\t/g, "    ").length + 2;
    return `<span class="code-line" style="--continuation:${indent}ch" data-line="${index + 1}">${line}</span>`;
  }).join("\n");
  return `<code class="kv-code">${output}</code>`;
}

export function highlightExamples(): void {
  for (const block of document.querySelectorAll("pre[data-kvlang]")) {
    block.innerHTML = highlightKv(block.textContent!);
  }
}
