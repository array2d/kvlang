import { build, languageModule, LayoutError } from "../../tool/webassembly/runtime.ts";
import { execFileSync } from "node:child_process";
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { extname, posix, relative, resolve, sep } from "node:path";

function expectation(source) {
  const lines = [];
  let block = false;
  for (const line of source.split(/\r?\n/)) {
    const marker = /^\/\/ (?:期望输出|Expected output)\s*:?\s*(.*)/.exec(line);
    if (marker) {
      if (marker[1]) lines.push(...marker[1].split(",").map(value => value.trim()).filter(Boolean));
      else block = true;
    } else if (block && /^\/\/ (?:  |\t)/.test(line)) {
      const value = line.slice(3).trim();
      if (value) lines.push(value);
    } else if (block && !line.startsWith("//")) break;
  }
  if (lines.length) return { expected: lines.join("\n") };
  const diagnostic = /^\/\/ 期望(错误|阻塞):\s*(.+)/m.exec(source);
  return diagnostic ? { [diagnostic[1] === "错误" ? "error" : "blocked"]: diagnostic[2] } : {};
}

function verifyPrograms(examples, previews, project) {
  const libraryPaths = JSON.parse(execFileSync("python3", ["-B", "tutorial/test.py", "--librarypaths"], {cwd: project}));
  const sources = new Map();
  const libraries = new Map();
  const compiler = new WebAssembly.Module(readFileSync(resolve(project, "tool/webassembly/target/wasm32-wasip1/release/kvlang.wasm")));
  const browser = Object.fromEntries(WebAssembly.Module.imports(compiler).filter(item => item.module === "browser")
    .map(item => [item.name, () => { throw new Error("DOM operation in a console program"); }]));
  const identify = languageModule(compiler, browser);
  const modules = new Map();
  const standard = resolve(project, "stdlib");
  for (const language of readdirSync(standard).sort()) {
    const entry = resolve(standard, language, language + ".kv");
    if (!existsSync(entry) || identify(readFileSync(entry, "utf8")) !== "") continue;
    const directory = resolve(standard, language);
    for (const filename of readdirSync(directory, {recursive: true}).sort()) {
      if (!filename.endsWith(".kv")) continue;
      const path = posix.join("stdlib", language, ...filename.split(sep)).normalize();
      const source = readFileSync(resolve(directory, filename), "utf8");
      const implementation = posix.join("stdlib", identify(source));
      if (!modules.has(implementation)) modules.set(implementation, []);
      modules.get(implementation).push(path);
      sources.set(path, source);
    }
  }
  function moduleFiles(file) {
    if (!sources.has(file)) sources.set(file, readFileSync(resolve(project, file), "utf8"));
    return [file, ...(modules.get(posix.dirname(file)) ?? [])];
  }
  let verified = 0;
  for (const [path, source] of examples) {
    const dependencies = libraryPaths[path]?.map(moduleFiles);
    const preview = previews.get(path.slice(0, -3));
    if (!dependencies || !preview.expected || preview.entry || preview.video || preview.image) continue;
    const files = dependencies.map(module => module.map(file => sources.get(file)));
    let output = "";
    try {
      const {runtime, identifier} = build(compiler, source, 1n, browser, files, text => { output += text; });
      if (runtime.advance(identifier, 100000) !== 1) continue;
      const lines = output.trimEnd().split("\n").filter(line => !/^__bench_(ns|us):/.test(line));
      if (lines.join("\n") !== preview.expected) continue;
    } catch (error) {
      if (error instanceof LayoutError) continue;
      throw new Error(path, {cause: error});
    }
    for (const file of dependencies.flat()) libraries.set(file, sources.get(file));
    Object.assign(preview, {runtime: "wasm32", dependencies});
    ++verified;
  }
  console.log("Verified CPU tutorials in WebAssembly:", verified);
  return Object.fromEntries(libraries);
}

export function tutorialPreviews(examples, root, assets) {
  const paths = new Set(examples.map(([path]) => path));
  const previews = new Map(examples.map(([path, source]) => [path.slice(0, -3), expectation(source)]));
  for (const file of assets) {
    const extension = extname(file);
    const path = relative(root, file).split(sep).join("/");
    const name = path.slice(0, -extension.length);
    if (![".png", ".jpg", ".webp", ".mp4", ".float32", ".txt", ".json"].includes(extension)) continue;
    if (!previews.has(name) && !examples.some(([path]) => path.startsWith(name + "/"))) {
      throw new Error("No tutorial for " + path);
    }
    const preview = previews.get(name) ?? {};
    if (extension === ".json") {
      const details = JSON.parse(readFileSync(file, "utf8"));
      if (details.entry) {
        details.entry = name + "/" + details.entry;
        if (!paths.has(details.entry)) throw new Error("Invalid entry in " + path);
      }
      if (details.turntable !== undefined && (!Number.isInteger(details.turntable) || details.turntable < 2)) {
        throw new Error("Expected a square grid of views in " + path);
      }
      if (details.shots) {
        if (!(details.framesPerSecond > 0) || details.shots[0]?.frame !== 0) throw new Error("Missing timeline origin in " + path);
        let previous = -1;
        for (const shot of details.shots) {
          if (!Number.isInteger(shot.frame) || shot.frame <= previous || !shot.en || !shot.zh) throw new Error("Invalid shot in " + path);
          previous = shot.frame;
        }
      }
      Object.assign(preview, details);
    } else if (extension === ".txt") {
      preview.output = readFileSync(file, "utf8").trimEnd();
    } else {
      const kind = extension === ".mp4" ? "video" : extension === ".float32" ? "depth" : "image";
      if (preview[kind]) throw new Error("Duplicate " + kind + " for " + name);
      preview[kind] = "/tutorial/" + path.split("/").map(encodeURIComponent).join("/");
    }
    previews.set(name, preview);
  }
  const featured = Array.from(previews.values()).filter(preview => preview.featured);
  if (featured.length > 1 || featured.some(preview => !preview.entry)) throw new Error("Expected one featured entry");
  const libraries = verifyPrograms(examples, previews, resolve(root, "../../.."));
  return {libraries, previews: Object.fromEntries(previews)};
}
