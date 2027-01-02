import { readFileSync } from "node:fs";
import { extname, relative, sep } from "node:path";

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
  return Object.fromEntries(previews);
}
