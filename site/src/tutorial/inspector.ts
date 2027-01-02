import type { Key } from "../../../tool/webassembly/browser";

const chinese = document.documentElement.lang.startsWith("zh");
const open = new Set(["/", "/lib/", "/lib/browser/", "/lib/browser/state/", "/lib/browser/event/", "/vthread/"]);

function element(tag: string, text: string, className = "") {
  const node = document.createElement(tag);
  node.textContent = text;
  node.className = className;
  return node;
}

function label(path: string) {
  if (path === "/") return path;
  const name = path.slice(path.lastIndexOf("/", path.length - 2) + 1);
  return name.replace(/^@\[2\]int32:(-?\d+),(-?\d+)$/, "[$1,$2]");
}

export class Inspector {
  readonly panel = document.createElement("section");
  private readonly tree = document.createElement("div");
  private readonly summary = document.createElement("span");
  private readonly entries = new Map<string, HTMLDetailsElement>();
  private readonly rows = new Map<string, Key>();
  private readonly previous = new Set<string>();

  constructor() {
    const heading = element("h3", "KVSpace");
    heading.append(this.summary);
    this.tree.className = "key-tree";
    this.panel.append(heading, this.tree);
  }

  private render(key: Key) {
    const {path, langtype, bytes, value} = key;
    const group = path.endsWith("/");
    let item = this.entries.get(path);
    if (!item) {
      item = document.createElement("details");
      item.dataset.key = path;
      item.open = open.has(path) || /^\/vthread\/@uint64:\d+\/$/.test(path);
      const parent = path.slice(0, path.lastIndexOf("/", path.length - 2) + 1);
      const container = path === "/" ? this.tree : this.entries.get(parent)!;
      const summary = document.createElement("summary");
      summary.title = path;
      item.append(summary);
      container.append(item);
      this.entries.set(path, item);
    }
    const summary = item.querySelector("summary")!;
    summary.replaceChildren(element("span", label(path), "key-name"));
    if (langtype) summary.append(element("span", langtype, "key-type"));
    if (group) return;
    if (value) summary.append(element("strong", value, "key-value"));
    const body = element("div", "", "key-info");
    body.append(element("code", path), element("span", bytes + " B"));
    if (value) body.append(element("pre", value));
    if (item.lastElementChild === summary) item.append(body);
    else item.lastElementChild!.replaceWith(body);
  }

  update(keys: Key[], written: Set<string>) {
    for (const path of this.previous) this.entries.get(path)?.classList.remove("written");
    this.previous.clear();
    const pending = new Set(this.rows.keys());
    for (const key of keys) {
      pending.delete(key.path);
      const old = this.rows.get(key.path);
      if (old?.value === key.value && old.langtype === key.langtype) continue;
      this.rows.set(key.path, key);
      this.render(key);
    }
    for (const path of pending) {
      if (!path.startsWith("/vthread/")) continue;
      this.entries.get(path)?.remove();
      this.entries.delete(path);
      this.rows.delete(path);
    }
    for (const path of written) {
      this.entries.get(path)?.classList.add("written");
      this.previous.add(path);
    }
    const count = written.size;
    this.summary.textContent = chinese ? "本次写入 " + count + " 个键" : count + (count === 1 ? " key written" : " keys written");
  }
}
