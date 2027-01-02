import "../home";
import { clearPreview, featured, previewFor, showPreview } from "./preview";
import "./styles.css";
import { highlightKv } from "../highlight";

const examples: [string, string][] = JSON.parse(document.getElementById("examples")!.textContent!);
const order = new Intl.Collator("en", { numeric: true });
const files = examples.sort(([left], [right]) => order.compare(left, right)).map(([path, source]) => {
  const parts = path.split("/");
  const filename = parts.pop()!;
  const group = parts.shift() ?? "";
  const encoded = path.split("/").map(encodeURIComponent).join("/");
  return { path, source, filename, group, preview: previewFor(path), folders: parts, encoded, hash: "#/" + encoded };
});
type Example = typeof files[number];
const groupNames = Array.from(new Set(files.map(file => file.group)));
const wrap = document.getElementById("wrap")!;
const groups = document.getElementById("groups")!;
const directory = document.getElementById("files")!;
const search = document.querySelector<HTMLInputElement>("#search")!;
const clear = document.getElementById("clear")!;
const viewer = document.getElementById("viewer")!;
const source = document.getElementById("source")!;
const title = document.getElementById("filename")!;
const github = document.querySelector<HTMLAnchorElement>("#github")!;
const language = document.querySelector<HTMLAnchorElement>("#language")!;
const message = document.getElementById("message")!;

function link(name: string, file: Example, current: boolean) {
  const item = document.createElement("a");
  item.href = file.hash;
  item.textContent = name;
  if (current) item.setAttribute("aria-current", "location");
  return item;
}

function renderDirectory(members: Example[], selected: Example) {
  const expanded = new Set(Array.from(directory.querySelectorAll<HTMLDetailsElement>("details[open]"), node => node.dataset.path));
  const folders = new Map<string, HTMLDetailsElement>();
  const root = document.createDocumentFragment();
  for (const file of members) {
    let parent: ParentNode = root;
    let path = "";
    for (const name of file.folders) {
      path += name + "/";
      let folder = folders.get(path);
      if (!folder) {
        folder = document.createElement("details");
        folder.dataset.path = file.group + "/" + path;
        folder.open = expanded.has(folder.dataset.path);
        const heading = document.createElement("summary");
        heading.textContent = name + "/";
        folder.append(heading);
        parent.append(folder);
        folders.set(path, folder);
      }
      if (file === selected || search.value) folder.open = true;
      parent = folder;
    }
    parent.append(link(file.filename, file, file === selected));
  }
  directory.replaceChildren(root);
  const active = directory.querySelector<HTMLElement>("[aria-current]")!;
  if (active.offsetTop < directory.scrollTop || active.offsetTop + active.offsetHeight > directory.scrollTop + directory.clientHeight) {
    directory.scrollTop = active.offsetTop - directory.clientHeight / 3;
  }
}

let visible: Example | undefined;

function render() {
  const query = search.value.trim().toLowerCase();
  clear.hidden = !search.value;
  const matches = files.filter(file => file.path.toLowerCase().includes(query));
  const selected = matches.find(file => file.hash === location.hash) ??
    (!query && !location.hash ? matches.find(file => file.path === featured) : undefined) ??
    (query || !location.hash || location.hash === "#/" ? matches[0] : undefined);
  language.hash = selected?.hash ?? location.hash;
  groups.replaceChildren();
  for (const group of groupNames) {
    const members = matches.filter(file => file.group === group);
    if (!members.length) continue;
    const first = members.find(file => file.path === featured) ?? members[0];
    const tab = link((group || "tutorial") + "/", first, group === selected?.group);
    if (first.preview.pending) tab.classList.add("pending");
    const count = document.createElement("span");
    count.textContent = String(members.length);
    tab.append(count);
    groups.append(tab);
  }
  viewer.hidden = !selected;
  message.hidden = !!selected;
  document.getElementById("missing")!.hidden = !matches.length;
  document.getElementById("empty")!.hidden = !!matches.length;
  if (!selected) {
    directory.replaceChildren();
    visible = undefined;
    clearPreview();
    return;
  }
  const members = matches.filter(file => file.group === selected.group);
  renderDirectory(members, selected);
  title.textContent = selected.path;
  github.href = github.dataset.root + selected.encoded;
  if (selected !== visible) {
    visible = selected;
    source.innerHTML = highlightKv(selected.source, true);
    source.scrollTo(0, 0);
    showPreview(selected);
  }
  const index = members.indexOf(selected);
  document.getElementById("position")!.textContent = (index + 1) + " / " + members.length;
  for (const [id, step] of [["previous", -1], ["next", 1]] as const) {
    const neighbor = members[index + step];
    const item = document.getElementById(id)!;
    if (neighbor) item.setAttribute("href", neighbor.hash);
    else item.removeAttribute("href");
  }
}

function resetSearch() {
  search.value = "";
  render();
}
wrap.addEventListener("click", () => {
  const wrapped = source.classList.toggle("wrapped");
  wrap.setAttribute("aria-pressed", String(wrapped));
});
document.getElementById("entry")!.addEventListener("click", () => { search.value = ""; });
search.addEventListener("input", render);
clear.addEventListener("click", () => { resetSearch(); search.focus(); });
message.querySelector("a")!.addEventListener("click", resetSearch);
window.addEventListener("hashchange", render);
render();
