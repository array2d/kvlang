import runtimeUrl from "./target/wasm32-wasip1/release/kvlang.wasm?url";

type Runtime = WebAssembly.Exports & {
  memory: WebAssembly.Memory;
  reserve(length: number): number;
  build(): number;
  result(): number;
  length(): number;
  inspect(all: number): void;
  run(first: bigint): bigint;
  pause(identifier: bigint): number;
  resume(identifier: bigint): number;
  fail(identifier: bigint): number;
};

export type Key = {path: string; langtype: string; bytes: number; value: string};
export type Status = "running" | "paused" | "error";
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

function systemImports(memory: () => ArrayBuffer, report: (text: string) => void) {
  const unavailable = () => 8;
  return {
    random_get(start: number, length: number) {
      crypto.getRandomValues(new Uint8Array(memory(), start, length));
      return 0;
    },
    clock_time_get(clock: number, _precision: bigint, address: number) {
      const time = clock === 0 ? BigInt(Date.now()) * 1000000n : BigInt(Math.floor(performance.now() * 1000000));
      new DataView(memory()).setBigUint64(address, time, true);
      return 0;
    },
    environ_sizes_get(count: number, bytes: number) {
      const view = new DataView(memory());
      view.setUint32(count, 0, true);
      view.setUint32(bytes, 0, true);
      return 0;
    },
    environ_get: () => 0,
    fd_write(descriptor: number, segments: number, count: number, result: number) {
      if (descriptor !== 2) return unavailable();
      const view = new DataView(memory());
      let total = 0;
      for (let index = 0; index < count; index++) {
        const start = view.getUint32(segments + 8 * index, true);
        const size = view.getUint32(segments + 8 * index + 4, true);
        report(decoder.decode(new Uint8Array(view.buffer, start, size)));
        total += size;
      }
      view.setUint32(result, total, true);
      return 0;
    },
    fd_close: unavailable, fd_fdstat_get: unavailable, fd_filestat_get: unavailable,
    fd_filestat_set_size: unavailable, fd_prestat_get: unavailable, fd_prestat_dir_name: unavailable,
    fd_read: unavailable, fd_seek: unavailable, path_open: unavailable,
    proc_exit(status: number) { throw new Error("WebAssembly exit " + status); },
  };
}

export async function run(source: string, host: HTMLElement, first: bigint, update: (state: Update) => void): Promise<Execution> {
  compiler ??= WebAssembly.compileStreaming(fetch(runtimeUrl));
  const module = await compiler;
  const root = host.shadowRoot!;
  const listeners = new AbortController();
  let runtime: Runtime;
  let diagnostics = "";
  let status: Status = "running";
  let written = new Set<string>();
  const instance = await WebAssembly.instantiate(module, {
    browser: documentImports(root, listeners.signal, dispatch),
    wasi_snapshot_preview1: systemImports(() => runtime.memory.buffer, text => { diagnostics += text; }),
  });
  runtime = instance.exports as Runtime;
  function result() {
    return new Uint8Array(runtime.memory.buffer, runtime.result(), runtime.length());
  }
  const bytes = new TextEncoder().encode(source);
  const input = runtime.reserve(bytes.length);
  new Uint8Array(runtime.memory.buffer, input, bytes.length).set(bytes);
  if (!runtime.build()) throw new Error(diagnostics.trim() || decoder.decode(result()));
  const program = await WebAssembly.compile(result());
  const literal = Object.fromEntries(WebAssembly.Module.imports(program)
    .filter(item => item.module === "literal").map(item => [item.name, new WebAssembly.Global({value: "externref"}, item.name)]));
  const application = await WebAssembly.instantiate(program, {
    runtime: {...runtime, written: (path: string) => written.add(path)}, literal,
  });
  const identifier = runtime.run(first);
  function refresh(all: boolean, error?: string) {
    runtime.inspect(Number(all));
    const keys: Key[] = JSON.parse(decoder.decode(result()));
    const state = keys.find(row => row.path === "/vthread/@uint64:" + identifier + "/‥status")!;
    status = state.value as Status;
    host.inert = status !== "running";
    update({keys, written, status, error});
    written = new Set();
  }
  function dispatch(handler: string, step?: bigint) {
    if (status !== "running") return;
    try {
      (application.exports[handler] as CallableFunction)(step);
    } catch (error) {
      runtime.fail(identifier);
      listeners.abort();
      refresh(true, String(error));
      return;
    }
    refresh(step === undefined);
  }
  function control(action: "pause" | "resume") {
    const result = runtime[action](identifier);
    if (result) throw new Error("vid " + identifier + " " + action + " failed (" + result + ")");
    written.add("/vthread/@uint64:" + identifier + "/‥status");
    refresh(false);
  }
  dispatch("page/mount");
  return {
    identifier,
    pause: () => control("pause"),
    resume: () => control("resume"),
    close() { listeners.abort(); root.replaceChildren(); },
  };
}
