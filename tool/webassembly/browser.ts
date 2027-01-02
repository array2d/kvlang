import runtimeUrl from "./target/wasm32-wasip1/release/kvlang.wasm?url";

import { build } from "./runtime";

export type Key = {path: string; langtype: string; bytes: number; value: string; hexadecimal?: string};
export type Status = "running" | "paused" | "done" | "error";
export type Update = {keys: Key[]; written: Set<string>; status: Status; error?: string};
export type Execution = {
  identifier: bigint;
  pause(): void;
  resume(): void;
  close(): void;
};

let compiler: Promise<WebAssembly.Module> | undefined;
const decoder = new TextDecoder();
const elements = new Set("article b button code div em fieldset footer h1 h2 h3 header input label legend li main ol output p section small span strong ul".split(" "));
const attributes = new Set("checked class disabled for hidden lang placeholder role title value".split(" "));
const events = new Set(["change", "click", "input"]);

function documentImports(root: ShadowRoot, signal: AbortSignal, dispatch: (name: string, step: bigint) => void) {
  const listeners = new WeakMap<Element, Set<string>>();
  function setTextContent(node: Element, value: string) {
    if (node.childElementCount) throw new Error("Expected a leaf element: " + node.id);
    node.textContent = value;
  }
  return {
    getElementById(identifier: string) {
      const node = root.getElementById(identifier);
      if (!node) throw new Error("No element in /lib/browser/document/: " + identifier);
      return node;
    },
    createElement(tag: string) {
      if (!elements.has(tag)) throw new Error("Unsupported element: " + tag);
      return document.createElement(tag);
    },
    setIdentifier(node: Element, identifier: string) {
      if (!identifier || root.getElementById(identifier)) throw new Error("Expected a unique element identifier: " + identifier);
      node.id = identifier;
    },
    appendChild(parent: Element, child: Element) { parent.appendChild(child); },
    setAttribute(node: Element, name: string, value: string) {
      const inputType = name === "type" && node instanceof HTMLInputElement && value === "checkbox";
      if (!inputType && !attributes.has(name) && !/^aria-[a-z-]+$/.test(name)) throw new Error("Unsupported attribute: " + name);
      node.setAttribute(name, value);
    },
    setTextContent,
    setIntegerText(node: Element, value: bigint) { setTextContent(node, String(value)); },
    checked(node: Element) {
      if (!(node instanceof HTMLInputElement) || node.type !== "checkbox") throw new Error("Expected a checkbox: " + node.id);
      return Number(node.checked);
    },
    addEventListener(node: Element, event: string, handler: string, step: bigint) {
      if (!events.has(event)) throw new Error("Unsupported event: " + event);
      const names = listeners.get(node) ?? new Set();
      if (names.has(event)) throw new Error("Duplicate listener: " + node.id + " " + event);
      names.add(event);
      listeners.set(node, names);
      node.addEventListener(event, () => dispatch(handler, step), {signal});
    },
  };
}

export async function run(source: string, host: HTMLElement, first: bigint,
                          libraries: string[][] | undefined, update: (state: Update) => void): Promise<Execution> {
  compiler ??= WebAssembly.compileStreaming(fetch(runtimeUrl));
  const module = await compiler;
  const root = host.shadowRoot!;
  const listeners = new AbortController();
  const output = document.createElement("pre");
  const {runtime, identifier, result, diagnostic} = build(module, source, first,
    documentImports(root, listeners.signal, dispatch), libraries, text => output.append(text));
  let status: Status = "running";
  let written = new Set<string>();
  let animation = 0;
  let application: WebAssembly.Instance;

  function refresh(all: boolean, error?: string) {
    runtime.inspect(Number(all));
    const keys: Key[] = JSON.parse(decoder.decode(result()));
    const state = keys.find(row => row.path === "/vthread/@uint64:" + identifier + "/‥status")!;
    status = state.value as Status;
    host.inert = !libraries && status !== "running";
    update({keys, written, status, error});
    written = new Set();
  }

  function fail(error: unknown) {
    runtime.fail(identifier);
    listeners.abort();
    refresh(true, error instanceof Error ? error.message : String(error));
  }

  function dispatch(handler: string, step?: bigint) {
    if (status !== "running") return;
    try {
      (application.exports[handler] as CallableFunction)(step);
    } catch (error) {
      fail(error);
      return;
    }
    refresh(step === undefined);
  }

  function advance() {
    let code: number;
    try {
      code = runtime.advance(identifier, 256);
      if (code < 0) throw new Error(diagnostic());
      if (!code) animation = requestAnimationFrame(advance);
    } catch (error) {
      fail(error);
      return;
    }
    refresh(code === 1);
  }

  function control(action: "pause" | "resume") {
    const result = runtime[action](identifier);
    if (result) throw new Error("vid " + identifier + " " + action + " failed (" + result + ")");
    if (libraries) {
      cancelAnimationFrame(animation);
      if (action === "resume") animation = requestAnimationFrame(advance);
    }
    written.add("/vthread/@uint64:" + identifier + "/‥status");
    refresh(Boolean(libraries) && action === "pause");
  }

  if (libraries) {
    root.replaceChildren(output);
    refresh(true);
    animation = requestAnimationFrame(advance);
  } else {
    const program = await WebAssembly.compile(result());
    const literal = Object.fromEntries(WebAssembly.Module.imports(program)
      .filter(item => item.module === "literal").map(item => [item.name, new WebAssembly.Global({value: "externref"}, item.name)]));
    application = await WebAssembly.instantiate(program, {
      runtime: {...runtime, written: (path: string) => written.add(path)}, literal,
    });
    dispatch("page/mount");
  }
  return {
    identifier,
    pause: () => control("pause"),
    resume: () => control("resume"),
    close() { cancelAnimationFrame(animation); listeners.abort(); root.replaceChildren(); },
  };
}
