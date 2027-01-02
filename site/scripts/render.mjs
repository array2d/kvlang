#!/usr/bin/env node
import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { copyFileSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { comparisons, historyTables, leaderboard, snapshot } from "../src/benchmark/core.js";

const SITE = resolve(fileURLToPath(new URL("..", import.meta.url)));
const REPO = resolve(SITE, "..");
const CONTENT = join(SITE, "content");
const TEMPLATES = join(SITE, "templates");

const PAGES = ["home", "tutorial", "runtimes", "kvtree", "benchmarks", "contributors", "sponsors"];

function get(obj, path) {
  return path.split(".").reduce((o, k) => (o == null ? undefined : o[k]), obj);
}

function escapeHtml(value) {
  return String(value)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

const VITE_PLACEHOLDER = /^[A-Z_]+$/;

function interpolate(tpl, data) {
  return tpl
    .replace(/\{\{\{\s*([^}]+?)\s*\}\}\}/g, (m, p) =>
      VITE_PLACEHOLDER.test(p) ? m : String(get(data, p) ?? ""),
    )
    .replace(/\{\{\s*([^}]+?)\s*\}\}/g, (m, p) =>
      VITE_PLACEHOLDER.test(p) ? m : escapeHtml(get(data, p) ?? ""),
    );
}

function expand(tpl, data) {
  const EACH = /\{\{#each\s+([^}]+?)\s*\}\}((?:(?!\{\{#each)[\s\S])*?)\{\{\/each\}\}/g;
  let out = tpl;
  for (;;) {
    const next = out.replace(EACH, (_, path, body) => {
      const arr = get(data, path);
      if (!Array.isArray(arr)) throw new Error(`each: not an array: ${path}`);
      return arr
        .map((item) =>
          interpolate(body, {
            ...data,
            ...(item && typeof item === "object" ? item : {}),
            this: item,
          }),
        )
        .join("");
    });
    if (next === out) return out;
    out = next;
  }
}

const directory = join(REPO, "benchmark/results");
const milestones = ["0.3.43", "0.2.16", "0.2.14", "0.2.12", "0.2.9", "0.2.5"];
const releases = new Map();
for (const name of readdirSync(directory).sort()) {
  const version = /^results-v(\d+\.\d+\.\d+)-\d{8}T\d{6}Z\.csv$/.exec(name);
  if (version) releases.set(version[1], name);
}
const newest = [...releases.keys()].sort((left, right) => right.localeCompare(left, "en", { numeric: true }))[0];
const versions = [newest, ...milestones].map(version => {
  const name = releases.get(version);
  return snapshot(name, readFileSync(join(directory, name), "utf8"));
});

function renderBenchmarks(section) {
  const latest = versions[0];
  const { labels } = section;
  const programs = Object.keys(latest.programs).sort();
  const comparisonsByMethod = comparisons(latest, labels);
  return {
    ...section,
    latest,
    programs,
    comparisons: comparisonsByMethod,
    count: comparisonsByMethod[0].count,
    ranking: leaderboard(latest, labels, "interpreted", 2),
    history: historyTables(versions, labels, programs[0], 2),
    measurements: JSON.stringify({ versions, labels }).replace(/</g, "\\u003c"),
  };
}

const treeValues = {
  "/device/keyboard/8/down": "[512]bool    down[26] = true",
  "/device/mouse/8/down": "[5]bool    [false, false, false, false, false]",
  "/device/window/8/renderer": "[]char/utf32    NVIDIA GeForce RTX 2060/PCIe/SSE2",
  "/lib/score/.param/[0,-1]": "*int64 #value",
  "/lib/score/.param/[0,-2]": "*int64 #scale",
  "/lib/score/.param/[0,-3]": "*int64 #bias",
  "/lib/score/.param/[0,1]": "*int64 #result",
  "/lib/score/.text/[0,0]": "rwfunc · 3 → 1",
  "/lib/score/.text/[1,0]": "rwfunc    affine",
  "/lib/score/.text/[1,-1]": "*[0,-1]    int64",
  "/lib/score/.text/[1,1]": "shifted:int64",
  "/lib/score/.text/[2,0]": "rwkernel    _mul",
  "/lib/score/.text/[2,1]": "*[0,1]    int64",
  "/lib/score/.text/[3,0]": "rwkernel    _return",
  "/lib/_max": "def _max(int64 #left, int64 #right) -> (int64 #result)",
  "/lib/_max/.implementation/cpu/c/target": "compute",
  "/lib/_max/.implementation/cpu/c/compiler": "clang",
  "/lib/_score/": "def _score(int64 #value, int64 #scale, int64 #bias) -> (int64 #result)",
  "/lib/_score/.param/[0,-1]": "int64 #value",
  "/lib/_score/.param/[0,1]": "int64 #result",
  "/lib/_score/.isa": "cpu/arm/aarch64",
  "/lib/_score/cpu/aarch64": "08 24 40 a9  0a 08 40 f9  e0 03 1f 2a\n28 29 08 9b  29 00 80 52  08 7d 08 9b\n28 00 00 f9  49 0c 00 39  c0 03 5f d6",
  "/lib/test/": "def test() -> () {\n    x:int64 = 3\n    y:int64 = 4\n    z:int64 = 5\n    answer:int64 = score(x, y, z)\n    println(answer)\n}",
  "/vthread/": "/vthread/@uint64:1/@uint32:2/",
  "/vthread/1/": "kvlang resume \"$store\" 1",
  "/vthread/1/‥status": "paused",
  "/vthread/1/‥pc": "stackid = 2    row = 1",
  "/vthread/1/1/‥lib": "/lib/test",
  "/vthread/1/1/x": "int64    3",
  "/vthread/1/1/y": "int64    4",
  "/vthread/1/1/z": "int64    5",
  "/vthread/1/2/": "[0,-1]  →  /vthread/1/1/x\n[0,-2]  →  /vthread/1/1/y\n[0,-3]  →  /vthread/1/1/z\n[0,1]   →  /vthread/1/1/answer",
  "/vthread/1/2/‥lib": "/lib/score",
  "/vthread/1/2/‥callpc": "stackid = 1    row = 4",
  "/vthread/1/2/‥returnpc": "stackid = 1    row = 5",
  "/vthread/1/2/[0,-1]": "/vthread/@uint64:1/@uint32:1/x",
  "/vthread/1/2/[0,-2]": "/vthread/@uint64:1/@uint32:1/y",
  "/vthread/1/2/[0,-3]": "/vthread/@uint64:1/@uint32:1/z",
  "/vthread/1/2/[0,1]": "/vthread/@uint64:1/@uint32:1/answer",
};

const treeLinks = {
  "/device/keyboard/8/down": ["/device/mouse/8/down", "/device/window/8/renderer"],
  "/device/mouse/8/down": ["/device/keyboard/8/down", "/device/window/8/renderer"],
  "/device/window/8/renderer": ["/device/keyboard/8/down", "/device/mouse/8/down"],
  "/lib/score/": ["/lib/_score/", "/vthread/1/2/"],
  "/lib/score/.src": ["/lib/score/.param/[0,-1]", "/lib/score/.text/[1,-1]"],
  "/lib/score/.param/[0,-1]": ["/lib/score/.text/[1,-1]", "/vthread/1/2/[0,-1]"],
  "/lib/score/.param/[0,-2]": ["/vthread/1/1/y"],
  "/lib/score/.param/[0,-3]": ["/vthread/1/1/z"],
  "/lib/score/.param/[0,1]": ["/lib/_score/.param/[0,1]", "/vthread/1/2/[0,1]"],
  "/lib/score/.text/[0,0]": ["/lib/score/.param/"],
  "/lib/score/.text/[1,0]": ["/lib/affine/", "/lib/_score/"],
  "/lib/score/.text/[1,-1]": ["/vthread/1/2/[0,-1]", "/vthread/1/1/x"],
  "/lib/score/.text/[1,1]": ["/vthread/1/2/"],
  "/lib/score/.text/[2,0]": ["/lib/score/.text/[2,1]"],
  "/lib/score/.text/[2,1]": ["/vthread/1/2/[0,1]"],
  "/lib/score/.text/[3,0]": ["/vthread/1/2/‥returnpc"],
  "/lib/score/‥ctime": ["/lib/_score/"],
  "/lib/affine/": ["/lib/score/.text/[1,0]"],
  "/lib/math/": ["/lib/1/", "/lib/clamp/", "/lib/限定范围/"],
  "/lib/1/": ["/lib/clamp/", "/lib/限定范围/"],
  "/lib/1/.src": ["/lib/_max"],
  "/lib/clamp/": ["/lib/1/", "/lib/限定范围/"],
  "/lib/clamp/.src": ["/lib/1/.src"],
  "/lib/限定范围/": ["/lib/1/", "/lib/clamp/"],
  "/lib/限定范围/.src": ["/lib/1/.src"],
  "/lib/_max": ["/lib/_max/"],
  "/lib/_max/": ["/lib/_max", "/lib/_score/"],
  "/lib/_max/.param/": ["/lib/_max"],
  "/lib/_max/.src/": ["/lib/_max/.src/cpu/c/max.c"],
  "/lib/_max/.src/cpu/c/max.c": ["/lib/_max/.implementation/cpu/c/compiler"],
  "/lib/_max/.implementation/": ["/lib/_max/.implementation/cpu/c/target"],
  "/lib/_max/.implementation/cpu/c/target": ["/lib/_max/.src/cpu/c/max.c"],
  "/lib/_score/": ["/lib/score/", "/lib/_score/cpu/aarch64"],
  "/lib/_score/.param/": ["/lib/score/.param/"],
  "/lib/_score/.param/[0,-1]": ["/lib/score/.param/[0,-1]"],
  "/lib/_score/.param/[0,1]": ["/lib/score/.param/[0,1]"],
  "/lib/_score/.isa": ["/lib/_score/cpu/aarch64"],
  "/lib/_score/cpu/aarch64": ["/lib/_score/.isa"],
  "/lib/square/": ["/lib/_square/"],
  "/lib/square/.src": ["/lib/square/.target"],
  "/lib/square/.target": ["/lib/_square/.isa", "/lib/square/.src"],
  "/lib/_square/": ["/lib/square/"],
  "/lib/_square/.isa": ["/lib/_square/gpu/sm_75", "/lib/square/.target"],
  "/lib/_square/gpu/sm_75": ["/lib/_square/.isa", "/lib/square/.target"],
  "/lib/test/": ["/vthread/1/1/", "/lib/score/"],
  "/vthread/": ["/vthread/1/2/", "/vthread/1/‥pc"],
  "/vthread/1/‥status": ["/vthread/1/‥pc"],
  "/vthread/1/‥pc": ["/vthread/1/2/", "/lib/score/.text/[1,0]"],
  "/vthread/1/1/": ["/lib/test/", "/vthread/1/2/[0,1]"],
  "/vthread/1/1/‥lib": ["/lib/test/"],
  "/vthread/1/1/x": ["/vthread/1/2/[0,-1]", "/lib/score/.param/[0,-1]"],
  "/vthread/1/1/y": ["/vthread/1/2/[0,-2]"],
  "/vthread/1/1/z": ["/vthread/1/2/[0,-3]"],
  "/vthread/1/2/": ["/lib/score/", "/vthread/1/1/"],
  "/vthread/1/2/‥lib": ["/lib/score/.text/", "/vthread/1/‥pc"],
  "/vthread/1/2/‥callpc": ["/lib/test/"],
  "/vthread/1/2/‥returnpc": ["/lib/test/"],
  "/vthread/1/2/[0,-1]": ["/vthread/1/1/x", "/lib/score/.param/[0,-1]"],
  "/vthread/1/2/[0,-2]": ["/vthread/1/1/y"],
  "/vthread/1/2/[0,-3]": ["/vthread/1/1/z"],
  "/vthread/1/2/[0,1]": ["/lib/score/.param/[0,1]", "/vthread/1/1/"],
};

function typedPath(path) {
  return path.replace(/^\/(vthread|device\/[^/]+)\/(\d+)\//, "/$1/@uint64:$2/")
    .replace(/(@uint64:\d+\/)(\d+)\//, "$1@uint32:$2/")
    .replace(/\/\[(\d+,-?\d+)\]$/, "/@[2]int32:$1");
}

function renderTree({ kvtree: tree, home, locale }) {
  const paths = Object.keys(tree.keys);
  const children = new Map(paths.map(path => [path, []]));
  for (const path of paths.slice(1)) {
    const parent = path.slice(0, path.lastIndexOf("/", path.length - 2) + 1);
    children.get(parent).push(path);
  }
  const open = new Set(["/", "/lib/", "/lib/score/", "/vthread/"]);
  const sources = home.features.find(item => item.code.startsWith("def affine")).code.split("\n\n");
  const libraryFiles = { math: "math/0.kv", 1: "math.kv", clamp: "English/English.kv", 限定范围: "中文/中文.kv" };
  const previews = {
    ...treeValues,
    "/lib/score/": sources[1],
    "/lib/score/.src": sources[1],
    "/lib/square/.src": targetProgram.split("\n\n")[0],
    "/lib/square/.target": targetArchitecture.slice("on ".length),
    "/lib/_square/.isa": "gpu/nvidia/sm_75",
    "/lib/_square/gpu/sm_75": "[2600]uint8    cubin",
    "/lib/affine/": sources[0],
    "/lib/math/": "/lib/math/Pi\n/lib/math/E\n/lib/math/Tau",
    ...Object.fromEntries(["1", "clamp", "限定范围"].map(name => {
      const source = readFileSync(join(REPO, "stdlib", libraryFiles[name]), "utf8");
      return [`/lib/${name}/.src`, source.match(new RegExp(`^def ${name}\\([^]+?^}`, "m"))[0]];
    })),
    "/lib/_max/.src/cpu/c/max.c": readFileSync(join(REPO, "rwkernel/_max.c"), "utf8").trim(),
  };
  const name = path => path === "/" ? path : path.match(/[^/]+\/?$/)[0];
  function branch(path) {
    const group = path.endsWith("/");
    const label = `<a href="#${path}" class="${group ? "group" : "value"}"><code>${name(path)}</code><span>${escapeHtml(tree.keys[path].title)}</span></a>`;
    const nested = children.get(path);
    if (!nested.length) return `<li>${label}</li>`;
    return `<li><details${open.has(path) ? " open" : ""}><summary>${label}</summary><ul>${nested.map(branch).join("")}</ul></details></li>`;
  }
  function links(title, targets, short) {
    if (!targets.length) return "";
    const rows = targets.map(target =>
      `<a href="#${target}"><code>${short ? name(target) : target}</code><span>${escapeHtml(tree.keys[target].title)}</span></a>`);
    return `<h3>${title}</h3><div class="key-links">${rows.join("")}</div>`;
  }
  tree.branches = `<ul>${branch("/")}</ul>`;
  tree.inspector = paths.map((path, index) => {
    const { title, body } = tree.keys[path];
    const typed = typedPath(path);
    const preview = previews[path];
    const highlight = preview && /^(?:def |rwfunc|rwkernel|\*?int64 #)/.test(preview) ? " data-kvlang" : "";
    const file = path.startsWith("/lib/") && libraryFiles[path.split("/")[2]];
    const source = `/stdlib/${locale === "en" ? "?lang=en" : ""}#/stdlib/${file}`;
    return `<article data-path="${path}"${path === "/lib/score/" ? "" : " hidden"}>
      <div class="address"><span>${path.endsWith("/") ? tree.group : tree.leaf}</span>
        <code${typed === path ? ` id="key-${index}"` : ""}>${path}</code>
        <button type="button" data-copy="#key-${index}">${tree.copy}</button></div>
      <h2>${escapeHtml(title)}</h2>
      <p>${escapeHtml(body)}</p>
      ${typed !== path ? `<div class="strict">${tree.strict}<code id="key-${index}">${typed}</code></div>` : ""}
      ${preview ? `<pre class="code"${highlight}><code>${escapeHtml(preview)}</code></pre>` : ""}
      ${file ? `<a class="fact" href="${source}">stdlib/${file} →</a>` : ""}
      ${links(tree.children, children.get(path), true)}
      ${links(tree.related, treeLinks[path] ?? [], false)}
    </article>`;
  }).join("");
}

function git(...parameters) {
  const { status, stdout } = spawnSync("git", parameters, { cwd: REPO, encoding: "utf8", maxBuffer: Infinity });
  if (status !== 0) throw new Error(`git ${parameters[0]} failed`);
  return stdout.trimEnd();
}

const githubAccountByEmailDigest = new Map([
  ["068e4639bc5a03380c6490f83926bc94d9f74391e18b31cbe4dd80cc02cf3563", "miaobyte"],
  ["c7586a3023f5e6cbbbd19f7a259659e50a39d0d28db0db77715d62db19948e1f", "miaobyte"],
  ["f8ec7f98e03ec92f94a6c2ed8ee0d49acac01fde538452b0c9ee754a14911e84", "miaobyte"],
  ["faefb9173fcf1d7d0205e5c8ed3e31de8cef1b0be9e9488c82fc1e95404d1fcf", "miaobyte"],
  ["3c205d8fc749f72977b9331e3179773c315bb1f4860c366de2abe9ec9337730b", "web-flow"],
  ["d3dfd51c051b8276caca3a531876418aa9906971488d97bf11441a65996c4e6d", "carsontung666"],
  ["e9b5c78edc303514f26c26ff7617dea19941d42249f701d15bc45dac8fc9bd8f", "carsontung666"],
  ["cd29c5ac348a026a3ec5286890908fffb5bf6ab77f20672171be323a70c95026", "claude"],
]);
const contributions = { committer: new Map(), author: new Map() };

function countContribution(commit, role, email) {
  const digest = createHash("sha256").update(email).digest("hex");
  const account = githubAccountByEmailDigest.get(digest);
  if (!account) throw new Error(`Missing verified GitHub account for the ${role} of commit ${commit}`);
  const counts = contributions[role];
  counts.set(account, (counts.get(account) ?? 0) + 1);
}

const [revision, shallow] = git("rev-parse", "HEAD", "--is-shallow-repository").split("\n");
let commitCount = 0;
for (const record of git("log", "--format=%h%x00%ae%x00%ce", revision).split("\n")) {
  const [commit, author, committer] = record.split("\0");
  countContribution(commit, "author", author);
  countContribution(commit, "committer", committer);
  commitCount++;
}

function contributionGroup(role, title) {
  const members = [...contributions[role]].sort(([left, leftCount], [right, rightCount]) =>
    rightCount - leftCount || left.localeCompare(right, "en"));
  const rows = members.map(([account, count]) => {
    const share = (count / commitCount * 100).toFixed(2) + "%";
    return `<tr><th scope="row"><a href="https://github.com/${account}">${account}</a></th><td>${count}</td>
      <td><div class="share"><span aria-hidden="true" style="--share:${share}"></span>${share}</div></td></tr>`;
  });
  return { role, title, total: members.length, checked: role === "committer" ? "checked" : "", rows: rows.join("") };
}

function render(template, data) {
  return interpolate(expand(template, data), data);
}

copyFileSync(join(SITE, "node_modules/@fontsource-variable/inter/LICENSE"), join(SITE, "public/inter-LICENSE.txt"));
for (const language of ["en", "zh"]) {
  const filename = `kvlang-architecture.${language}.png`;
  copyFileSync(join(REPO, "docs", filename), join(SITE, "public/img", filename));
}
const readme = readFileSync(join(REPO, "README.md"), "utf8");
const chineseReadme = readFileSync(join(REPO, "README_CN.md"), "utf8");
const examples = readme.split("```kv\n").slice(1).map(block => block.split("\n```")[0]);
const targetProgram = examples.find(block => block.startsWith("def square(") && block.includes(" on gpu/"));
if (!targetProgram || !chineseReadme.includes(targetProgram)) throw new Error("Check the on example in both READMEs");
const targetArchitecture = targetProgram.match(/on gpu\/[^\s{]+/)[0];
const orderPrograms = [
  ["zh-CN", "中文", "处理订单"],
  ["en", "English", "process_orders"],
  ["fr", "Français", "traiter_les_commandes"],
  ["ru", "Русский", "обработать_заказы"],
].map(([language, name, entry]) => {
  const source = examples.find(block => block.startsWith(`def ${entry}(`));
  if (!source || !chineseReadme.includes(source)) throw new Error(`Check ${entry} in both READMEs`);
  const [workflow, shipping, verification] = source.split(/\n\n(?=def )/);
  const start = workflow.indexOf("{");
  if (start < 0 || !verification) throw new Error(`Incomplete order example for ${entry}`);
  const signature = workflow.slice(0, start).trimEnd();
  return { language, name, signature, implementation: workflow.slice(start), shipping, verification };
});
const navigation = readFileSync(join(TEMPLATES, "navigation.html"), "utf8");
function renderPage(section, locale) {
  const data = JSON.parse(readFileSync(join(CONTENT, locale + ".json"), "utf8"));
  const tpl = readFileSync(join(TEMPLATES, section + ".html"), "utf8");
  const language = section === "home" ? data.nav.switch : data[section].nav.switch;
  for (const item of data.nav.items) {
    item.current = item.href === data.nav.home + section + "/" ? 'aria-current="page"' : "";
  }
  data.navigation = render(navigation, { nav: data.nav, language });
  const out = join(SITE, data.nav.home, section === "home" ? "" : section, "index.html");
  mkdirSync(dirname(out), { recursive: true });
  data.tutorial.revision = revision;
  if (section === "kvtree") renderTree(data);
  if (section === "benchmarks") data.benchmarks = renderBenchmarks(data.benchmarks);
  if (section === "sponsors") data.sponsors.names.sort((left, right) => left.localeCompare(right, locale));
  if (section === "contributors") {
    const { contributors } = data;
    data.history = {
      revision, shortRevision: revision.slice(0, 8), commitCount,
      source: shallow === "true" ? contributors.shallow : contributors.complete,
      groups: [
        contributionGroup("committer", contributors.committers),
        contributionGroup("author", contributors.authors),
      ],
    };
  }
  if (section === "home") {
    data.targetProgram = targetProgram;
    data.targetArchitecture = targetArchitecture;
    data.orderPrograms = orderPrograms.map(program => {
      const selected = program.language === data.meta.lang;
      return { ...program, selected, tabIndex: selected ? 0 : -1, hidden: selected ? "" : "hidden" };
    });
    const { features, start } = data.home;
    for (const item of [...features, start.sourceBuild, start.example]) {
      const attribute = item.language === "shell" ? "" : " data-kvlang";
      item.codeHtml = item.code ? `<pre class="code"${attribute}><code>${escapeHtml(item.code)}</code></pre>` : "";
    }
  }
  const html = render(tpl, data);
  writeFileSync(out, html);
  console.log(`render ${locale}.json + ${section}.html -> ${out}`);
}

for (const section of PAGES) {
  for (const locale of ["en", "zh"]) renderPage(section, locale);
}
