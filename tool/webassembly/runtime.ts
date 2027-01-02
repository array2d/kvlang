type Runtime = WebAssembly.Exports & {
  memory: WebAssembly.Memory;
  reserve(length: number): number;
  language_module(): number;
  build(interpreted: number, first: bigint): number;
  result(): number;
  length(): number;
  inspect(all: number): void;
  run(entry: number): bigint;
  advance(identifier: bigint, instructions: number): number;
  pause(identifier: bigint): number;
  resume(identifier: bigint): number;
  fail(identifier: bigint): number;
};

export class LayoutError extends Error {}

const decoder = new TextDecoder();

function systemImports(memory: () => ArrayBuffer, report: (text: string) => void, output: (text: string) => void) {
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
      if (descriptor !== 1 && descriptor !== 2) return unavailable();
      const view = new DataView(memory());
      let total = 0;
      for (let index = 0; index < count; index++) {
        const start = view.getUint32(segments + 8 * index, true);
        const size = view.getUint32(segments + 8 * index + 4, true);
        const text = decoder.decode(new Uint8Array(view.buffer, start, size));
        if (descriptor === 1) output(text);
        else report(text);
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

function instantiate(module: WebAssembly.Module, browser: WebAssembly.ModuleImports, output: (text: string) => void) {
  let diagnostics = "";
  let runtime: Runtime;
  const report = (text: string) => { diagnostics += text; };
  const system = systemImports(() => runtime.memory.buffer, report, output);
  runtime = new WebAssembly.Instance(module, {browser, wasi_snapshot_preview1: system}).exports as Runtime;
  function result() {
    return new Uint8Array(runtime.memory.buffer, runtime.result(), runtime.length());
  }
  function request(text: string, operation: () => number) {
    const bytes = new TextEncoder().encode(text);
    const input = runtime.reserve(bytes.length);
    new Uint8Array(runtime.memory.buffer, input, bytes.length).set(bytes);
    if (!operation()) throw new LayoutError(diagnostics.trim() || decoder.decode(result()));
    diagnostics = "";
  }
  return {runtime, request, result, diagnostic: () => diagnostics.trim()};
}

export function languageModule(module: WebAssembly.Module, browser: WebAssembly.ModuleImports) {
  const {runtime, request, result} = instantiate(module, browser, () => {});
  return (source: string) => {
    request(source, runtime.language_module);
    return decoder.decode(result());
  };
}

export function build(module: WebAssembly.Module, source: string, first: bigint, browser: WebAssembly.ModuleImports,
                      libraries: string[][] | undefined, output: (text: string) => void) {
  const {runtime, request, result, diagnostic} = instantiate(module, browser, output);
  request(libraries ? JSON.stringify([libraries, source]) : source, () => runtime.build(Number(Boolean(libraries)), first));
  const identifier = runtime.run(libraries ? runtime.result() : 0);
  if (!identifier) throw new Error(diagnostic());
  return {runtime, identifier, result, diagnostic};
}
