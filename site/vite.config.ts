import { defineConfig, type Plugin } from "vite";
import { execSync } from "node:child_process";
import { readdirSync, readFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import extension from "../extensions/kvlang/package.json";

const SITE = fileURLToPath(new URL(".", import.meta.url));
const projects = [
  ["kvspace", "https://github.com/array2d/kvspace"],
  ["deepx", "https://github.com/array2d/deepx"],
  ["deepx-infer", "https://array2d.github.io/deepx-infer/"],
  ["kvtorch", "https://array2d.github.io/kvtorch/"],
  ["byteseek", "https://github.com/array2d/byteseek"],
];
const REPO = resolve(SITE, "..");

function kvlangColors(): Plugin {
  const palette = extension.contributes.configurationDefaults["editor.tokenColorCustomizations"];
  const colors = (rules: { scope: string | string[], settings: { foreground: string } }[]) =>
    Object.fromEntries(rules.flatMap(({ scope, settings }) =>
      [scope].flat().map(name => [name, settings.foreground])));
  const light = colors(palette["[*Light*]"].textMateRules);
  const dark = colors(palette["[*Dark*][Default High Contrast]"].textMateRules);
  return {
    name: "kvlang-colors",
    enforce: "pre",
    transform(source, filename) {
      if (filename !== resolve(SITE, "src/highlight.css")) return;
      return source.replace(/kvlang-color\(([\w.-]+)\)/g, (_, scope) => {
        if (!light[scope] || !dark[scope]) throw new Error(`Missing kvlang color for ${scope}`);
        return `light-dark(${light[scope]}, ${dark[scope]})`;
      });
    },
  };
}

function git(cmd: string, fallback: string): string {
  try {
    return execSync(cmd, {
      cwd: REPO,
      encoding: "utf8",
      stdio: ["ignore", "pipe", "ignore"],
    }).trim();
  } catch {
    return fallback;
  }
}

function countFiles(dir: string, ext: string): number {
  let n = 0;
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const p = join(dir, entry.name);
    if (entry.isDirectory()) n += countFiles(p, ext);
    else if (entry.name.endsWith(ext)) n++;
  }
  return n;
}

function countAnchoredTutorials(dir: string): number {
  let n = 0;
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const p = join(dir, entry.name);
    if (entry.isDirectory()) n += countAnchoredTutorials(p);
    else if (entry.name.endsWith(".kv") && readFileSync(p, "utf8").includes("// 期望输出"))
      n++;
  }
  return n;
}

let cached: Record<string, string> | null = null;

function info(): Record<string, string> {
  if (cached) return cached;
  const version = git("git describe --tags --abbrev=0", "dev");
  const date =
    version === "dev" ? "dev" : git(`git log -1 --format=%cs ${version}`, "dev");
  cached = {
    KVSPACE_PROJECTS: projects.map(([name, href]) => `<a href="${href}">${name}</a>`).join(""),
    VERSION: version,
    DATE: date,
    SPEC_COUNT: String(countFiles(join(REPO, "stdlib/kvlang/spec"), ".kv")),
    TUTORIAL_COUNT: String(countAnchoredTutorials(join(REPO, "tutorial/cpu")) + countAnchoredTutorials(join(REPO, "tutorial/cuda"))),
  };
  return cached;
}

function kvInfo(): Plugin {
  return {
    name: "kv-info",
    transformIndexHtml(html) {
      const map = info();
      return Object.entries(map).reduce(
        (s, [k, v]) => s.split(`{{${k}}}`).join(v),
        html,
      );
    },
  };
}

export default defineConfig({
  base: "/",
  plugins: [kvInfo(), kvlangColors()],
  server: { fs: { allow: [SITE, join(REPO, "stdlib")] } },
  build: {
    rollupOptions: {
      input: {
        main: resolve(SITE, "index.html"),
        missing: resolve(SITE, "404.html"),
        zh: resolve(SITE, "zh/index.html"),
        stdlib: resolve(SITE, "stdlib/index.html"),
        runtimes: resolve(SITE, "runtimes/index.html"),
        zhRuntimes: resolve(SITE, "zh/runtimes/index.html"),
        kvtree: resolve(SITE, "kvtree/index.html"),
        zhKvtree: resolve(SITE, "zh/kvtree/index.html"),
        benchmarks: resolve(SITE, "benchmarks/index.html"),
        zhBenchmarks: resolve(SITE, "zh/benchmarks/index.html"),
        contributors: resolve(SITE, "contributors/index.html"),
        zhContributors: resolve(SITE, "zh/contributors/index.html"),
        sponsors: resolve(SITE, "sponsors/index.html"),
        zhSponsors: resolve(SITE, "zh/sponsors/index.html"),
      },
    },
  },
});
