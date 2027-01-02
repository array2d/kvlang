import type { Key } from "../../../tool/webassembly/browser";

const chinese = document.documentElement.lang.startsWith("zh");
const documentKeys = new Set(["/lib/", "/lib/browser/", "/lib/browser/state/", "/lib/browser/event/"]);

function parent(path: string) {
  return path.slice(0, path.lastIndexOf("/", path.length - 2) + 1);
}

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

  private readonly frames = new Set<string>();

  constructor(private readonly interpreted: boolean) {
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
      const container = path === "/" ? this.tree : this.entries.get(parent(path));
      if (!container || (container instanceof HTMLDetailsElement && !container.open)) return;
      item = document.createElement("details");
      item.dataset.key = path;
      item.open = path === "/" || path === "/vthread/" || (!this.interpreted && documentKeys.has(path)) ||
        /^\/vthread\/@uint64:\d+\/(@uint32:\d+\/)?$/.test(path);
      const node = item;
      if (group) node.addEventListener("toggle", () => {
        if (!node.open) return;
        for (const child of this.rows.values()) {
          if (!this.entries.has(child.path) && parent(child.path) === path) this.render(child);
        }
      });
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
    if (key.hexadecimal) {
      const end = 32 + 2 * bytes;
      const parts = [key.hexadecimal.slice(0, 32), key.hexadecimal.slice(32, end), key.hexadecimal.slice(end)];
      const labels = ["head", "body", "attr"];
      const data = element("dl", "", "key-bytes");
      parts.forEach((part, index) => {
        if (part) data.append(element("dt", labels[index]), element("dd", part.match(/.{1,16}/g)!.map(word => word.match(/../g)!.join(" ")).join("\n")));
      });
      body.append(data);
    }
    if (item.lastElementChild === summary) item.append(body);
    else item.lastElementChild!.replaceWith(body);
  }

  update(keys: Key[], written: Set<string>) {
    for (const path of this.previous) this.entries.get(path)?.classList.remove("written");
    this.previous.clear();
    const pending = new Set(keys[0].path === "/" ? this.rows.keys() : this.frames);
    let position: string[] = [];
    for (const key of keys) {
      pending.delete(key.path);
      if (key.path.startsWith("/vthread/")) this.frames.add(key.path);
      if (key.path.endsWith("/‥pc")) position = key.value.slice(1, -1).split(",");
      const old = this.rows.get(key.path);
      if (old?.value === key.value && old.langtype === key.langtype && old.bytes === key.bytes && old.hexadecimal === key.hexadecimal) continue;
      if (old && this.interpreted && !key.path.endsWith("/")) written.add(key.path);
      this.rows.set(key.path, key);
      this.render(key);
    }
    for (const path of pending) {
      this.frames.delete(path);
      this.entries.get(path)?.remove();
      this.entries.delete(path);
      this.rows.delete(path);
    }
    for (const path of written) {
      this.entries.get(path)?.classList.add("written");
      this.previous.add(path);
    }
    if (this.interpreted) {
      const [stack, row] = position;
      this.summary.textContent = chinese ? "栈 " + stack + " · 指令 " + row : "Frame " + stack + " · Instruction " + row;
      return;
    }
    const count = written.size;
    this.summary.textContent = chinese ? "本次写入 " + count + " 个键" : count + (count === 1 ? " key written" : " keys written");
  }
}
