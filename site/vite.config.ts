import { defineConfig, type Plugin } from "vite";
import { execSync } from "node:child_process";
import { readdirSync, readFileSync } from "node:fs";
import { join, relative, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";
import { tutorialPreviews } from "./scripts/tutorial.mjs";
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

const tutorial = join(REPO, "tutorial");
const previews = join(SITE, "public/tutorial");

function files(directory: string, extension: string): string[] {
  return readdirSync(directory, { withFileTypes: true }).flatMap(entry => {
    const path = join(directory, entry.name);
    if (entry.isDirectory()) return files(path, extension);
    return entry.isFile() && entry.name.endsWith(extension) ? [path] : [];
  });
}

let cached: Record<string, string> | null = null;

function info(): Record<string, string> {
  if (cached) return cached;
  const version = git("git describe --tags --abbrev=0", "dev");
  const date =
    version === "dev" ? "dev" : git(`git log -1 --format=%cs ${version}`, "dev");
  const examples = files(tutorial, ".kv").map(path =>
    [relative(tutorial, path).split(sep).join("/"), readFileSync(path, "utf8")]);
  cached = {
    KVSPACE_PROJECTS: projects.map(([name, href]) => `<a href="${href}">${name}</a>`).join(""),
    VERSION: version,
    DATE: date,
    SPEC_COUNT: String(files(join(REPO, "stdlib/kvlang/spec"), ".kv").length),
    TUTORIAL_COUNT: String(examples.length),
    TUTORIAL_PREVIEWS: JSON.stringify(tutorialPreviews(examples, previews, files(previews, ""))).replaceAll("<", "\\u003c"),
    TUTORIAL_FILES: JSON.stringify(examples).replaceAll("<", "\\u003c"),
  };
  return cached;
}

function kvInfo(): Plugin {
  return {
    name: "kv-info",
    configureServer(server) {
      server.watcher.add(tutorial);
      server.watcher.on("all", (_, path) => {
        if ((path.startsWith(tutorial + sep) && path.endsWith(".kv")) || path.startsWith(previews + sep)) {
          cached = null;
          server.ws.send({ type: "full-reload" });
        }
      });
    },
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
        tutorial: resolve(SITE, "tutorial/index.html"),
        zhTutorial: resolve(SITE, "zh/tutorial/index.html"),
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
