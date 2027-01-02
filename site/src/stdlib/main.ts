import "../kvspace";
import "../styles.css";
import { files } from "./github";
import { renderSidebar } from "./tree";
import { renderKvDoc } from "./kvdoc";

const english = new URLSearchParams(location.search).get("lang") === "en";
const home = english ? "/" : "/zh/";
document.documentElement.lang = english ? "en" : "zh-CN";
if (english) document.querySelector(".projects summary span")!.textContent = " projects";
document.querySelector<HTMLAnchorElement>(".brand")!.href = home;
for (const [section, label] of Object.entries({ tutorial: "Tutorials", kvtree: "KVTree", contributors: "Contributors", sponsors: "Sponsors" })) {
  const link = document.querySelector<HTMLAnchorElement>("#" + section)!;
  link.href = home + section + "/";
  if (english) link.textContent = label;
}
document.querySelector("#theme")!.setAttribute("aria-label", english ? "Toggle dark mode" : "切换深色模式");

const directory = document.querySelector<HTMLButtonElement>("#directory")!;
const language = document.querySelector<HTMLAnchorElement>("#language")!;
const sidebar = document.querySelector<HTMLElement>("#sidebar")!;
const content = document.querySelector<HTMLElement>("#content")!;
directory.textContent = english ? "Files" : "目录";
language.textContent = english ? "中文" : "English";

function browse(open: boolean): void {
  directory.setAttribute("aria-expanded", String(open));
  sidebar.classList.toggle("visible", open);
  sidebar.querySelector(".file.active")?.scrollIntoView({ block: "nearest" });
}

function route(): void {
  const path = location.hash.startsWith("#/") ? decodeURIComponent(location.hash.slice(2)).normalize() : "";
  language.href = (english ? "/stdlib/" : "/stdlib/?lang=en") + location.hash;
  sidebar.innerHTML = renderSidebar(files, path);
  browse(false);
  content.scrollTop = 0;
  document.title = `${path || "stdlib"} · kvlang`;
  if (!path) {
    content.innerHTML = `<article class="doc">
      <h1 class="doc-title">${english ? "Standard library" : "标准库"}</h1>
      <p>${english ? "Browse KVLang source and the original Chinese specification. Choose a file or start with an example." : "选择文件阅读 KVLang 源码和语言规范，或从下面的例子开始。"}</p>
      <ul class="guide">
        <li><a href="#/stdlib/math.kv">math.kv</a> · <a href="#/stdlib/math/0.kv">math/0.kv</a> · ${english ? "Numbered implementations and constants" : "编号实现与数学常量"}</li>
        <li><a href="#/stdlib/中文/中文.kv">中文/中文.kv</a> · <a href="#/stdlib/English/English.kv">English/English.kv</a> · ${english ? "Two ways to call the same functions" : "用不同语言调用同一组函数"}</li>
        <li><a href="#/stdlib/中文/骨骼.kv">中文/骨骼.kv</a> · <a href="#/stdlib/English/skeleton.kv">English/skeleton.kv</a> · ${english ? "Two names for skeleton/1" : "共用 skeleton/1 的骨骼绑定"}</li>
        <li><a href="#/stdlib/ndarray/algorithms.kv">ndarray/algorithms.kv</a> · ${english ? "Array operations" : "连续数组运算"}</li>
        <li><a href="#/stdlib/kvlang/spec/01-词法/03-注释.kv">${english ? "Comments and parameter names" : "注释与参数注释名"}</a></li>
        <li><a href="https://github.com/array2d/kvlang/blob/main/stdlib/kvlang/spec/corespec.txt">corespec.txt</a> · ${english ? "Core rules" : "核心规则"}</li>
      </ul>
      <p id="agent-sources"><a href="https://github.com/array2d/kvlang/tree/main/stdlib">GitHub</a> ·
        <a href="https://api.github.com/repos/array2d/kvlang/git/trees/HEAD?recursive=1">${english ? "Source index" : "源文件清单"}</a></p></article>`;
    return;
  }
  const file = files.find(entry => entry.path === path);
  if (!file) {
    content.textContent = (english ? "File not found · " : "找不到文档 · ") + path;
    return;
  }
  const specification = path.startsWith("stdlib/kvlang/");
  const view = specification ? `<button id="source" aria-pressed="false">${english ? "Source" : "源码"}</button>` : "";
  content.innerHTML = `<article class="doc"><div class="file-heading">
    <h1 class="doc-title"><a href="#/">stdlib</a>/${file.path.slice(7)}</h1>
    ${view}<a href="${file.url}">GitHub ↗</a></div><div id="document">${renderKvDoc(file.source, false)}</div></article>`;
  content.querySelector<HTMLButtonElement>("#source")?.addEventListener("click", function () {
    const source = this.getAttribute("aria-pressed") === "false";
    this.setAttribute("aria-pressed", String(source));
    this.textContent = source ? (english ? "Read" : "正文") : (english ? "Source" : "源码");
    content.querySelector("#document")!.innerHTML = renderKvDoc(file.source, source);
  });
}

directory.onclick = () => browse(directory.getAttribute("aria-expanded") === "false");
sidebar.addEventListener("click", event => {
  if ((event.target as Element).closest("a")) browse(false);
});
window.addEventListener("hashchange", route);
route();
