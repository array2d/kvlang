import { highlightKv } from "../highlight";
import { renderMarkdown } from "./markdown";

export function renderKvDoc(source: string, showSource: boolean): string {
  const document = /(?:^|\n)lib \S+\/\s*\{\s*r(#+)"([\s\S]*?)"\1\s*->\s*\/lib\/\S+\s*}\s*$/.exec(source);
  if (!showSource && document) return `<div class="md" lang="zh-CN">${renderMarkdown(document[2])}</div>`;
  return `<pre class="block">${highlightKv(source)}</pre>`;
}
