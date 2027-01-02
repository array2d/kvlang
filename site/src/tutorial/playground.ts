import { run, type Execution, type Status } from "../../../tool/webassembly/browser";
import { highlightKv } from "../highlight";
import { Inspector } from "./inspector";
import documentStyle from "./document.css?inline";
import "./playground.css";

const chinese = document.documentElement.lang.startsWith("zh");
const viewer = document.getElementById("viewer")!;
const source = document.getElementById("source")!;
const editor = document.querySelector<HTMLTextAreaElement>("#editor")!;
const controls = document.getElementById("controls")!;
const selector = document.querySelector<HTMLSelectElement>("#vid")!;
const start = document.querySelector<HTMLButtonElement>("#run")!;
const pause = document.querySelector<HTMLButtonElement>("#pause")!;
const resume = document.querySelector<HTMLButtonElement>("#resume")!;
const status = document.getElementById("execution")!;
const display = document.getElementById("display")!;
const inspector = document.getElementById("inspector")!;

type Thread = {
  source: string;
  host: HTMLElement;
  tree: Inspector;
  status: Status;
  option?: HTMLOptionElement;
  execution?: Execution;
  error?: string;
};

const threads = new Map<string, Thread>();
let nextIdentifier = 1n;
let libraries: string[][] | undefined;
let visible: Thread | undefined;
let generation = 0;

function buttons() {
  pause.disabled = !visible?.execution || visible.status !== "running";
  resume.disabled = !visible?.execution || visible.status !== "paused";
  selector.disabled = !threads.size || start.disabled;
}

function highlight() {
  source.innerHTML = highlightKv(editor.value);
  source.scrollTo(editor.scrollLeft, editor.scrollTop);
}

function show(thread: Thread) {
  if (visible !== thread && editor.value !== thread.source) {
    editor.value = thread.source;
    editor.scrollTo(0, 0);
    highlight();
  }
  visible = thread;
  const state = thread.execution || thread.error ? thread.status : "compiling";
  status.dataset.status = state;
  status.textContent = state;
  if (thread.error) {
    const error = document.createElement("pre");
    error.setAttribute("role", "alert");
    error.textContent = thread.error;
    display.replaceChildren(error);
  } else if (thread.host.parentElement !== display) {
    display.replaceChildren(thread.host);
  }
  if (thread.tree.panel.parentElement !== inspector) inspector.replaceChildren(thread.tree.panel);
  inspector.hidden = !thread.execution;
  buttons();
}

async function startThread() {
  const request = ++generation;
  const host = document.createElement("div");
  const style = document.createElement("style");
  style.textContent = documentStyle;
  const root = document.createElement("div");
  root.id = "root";
  host.attachShadow({ mode: "open" }).append(style, root);
  const thread: Thread = { source: editor.value, host, tree: new Inspector(Boolean(libraries)), status: "running" };
  start.disabled = true;
  selector.selectedIndex = -1;
  show(thread);
  try {
    const execution = await run(thread.source, host, nextIdentifier, libraries, update => {
      if (thread.option && thread.status !== update.status) thread.option.text = thread.option.value + " · " + update.status;
      thread.status = update.status;
      thread.error = update.error;
      thread.tree.update(update.keys, update.written);
      if (visible === thread) show(thread);
    });
    if (request !== generation) { execution.close(); return; }
    thread.execution = execution;
    nextIdentifier = execution.identifier + 1n;
    const identifier = String(execution.identifier);
    threads.set(identifier, thread);
    thread.option = new Option(identifier + " · " + thread.status, identifier);
    selector.add(thread.option);
    selector.value = identifier;
  } catch (error) {
    thread.error = error instanceof Error ? error.message : String(error);
    thread.status = "error";
  }
  if (request === generation) {
    start.disabled = false;
    show(thread);
  }
}

export function openPlayground(text: string, dependencies?: string[][]) {
  libraries = dependencies;
  viewer.classList.add("playground");
  source.setAttribute("aria-hidden", "true");
  source.tabIndex = -1;
  editor.hidden = controls.hidden = status.hidden = false;
  editor.value = text;
  editor.scrollTo(0, 0);
  highlight();
  void startThread();
}

export function closePlayground() {
  generation++;
  for (const thread of threads.values()) thread.execution!.close();
  threads.clear();
  libraries = undefined;
  visible = undefined;
  selector.replaceChildren();
  inspector.replaceChildren();
  editor.hidden = controls.hidden = status.hidden = inspector.hidden = true;
  viewer.classList.remove("playground");
  source.removeAttribute("aria-hidden");
  source.tabIndex = 0;
}

document.getElementById("new-thread")!.textContent = chinese ? "新建 vid" : "New vid";
start.title = chinese ? "新建线程并运行 (Ctrl / ⌘ + Enter)" : "Run in a new thread (Ctrl / ⌘ + Enter)";
pause.title = chinese ? "暂停所选线程" : "Pause the selected thread";
resume.title = chinese ? "恢复所选线程" : "Resume the selected thread";
selector.addEventListener("change", () => show(threads.get(selector.value)!));
start.addEventListener("click", startThread);
pause.addEventListener("click", () => visible!.execution!.pause());
resume.addEventListener("click", () => visible!.execution!.resume());
editor.addEventListener("input", highlight);
document.getElementById("wrap")!.addEventListener("click", () => {
  if (!editor.hidden) requestAnimationFrame(highlight);
});
editor.addEventListener("scroll", () => source.scrollTo(editor.scrollLeft, editor.scrollTop));
editor.addEventListener("keydown", event => {
  if ((event.ctrlKey || event.metaKey) && event.key === "Enter") {
    event.preventDefault();
    start.click();
  }
});
