#!/usr/bin/env node
import { readFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const SITE = resolve(fileURLToPath(new URL("..", import.meta.url)));
const REPO = resolve(SITE, "..");
const LOCALES = ["en", "zh"];

function collect(obj, out = []) {
  if (Array.isArray(obj)) {
    obj.forEach((v) => collect(v, out));
    return out;
  }
  if (obj && typeof obj === "object") {
    if (typeof obj.code === "string" && obj.code) out.push(obj);
    for (const v of Object.values(obj)) collect(v, out);
  }
  return out;
}

let checked = 0;
let failed = 0;

for (const locale of LOCALES) {
  const data = JSON.parse(readFileSync(join(SITE, "content", `${locale}.json`), "utf8"));
  for (const item of collect(data)) {
    const snippet = item.code;
    let src;
    try {
      src = readFileSync(join(REPO, item.source), "utf8");
    } catch {
      console.error(`FAIL ${locale}: source file missing: ${item.source}`);
      failed++;
      continue;
    }
    checked++;
    if (src.includes(snippet)) {
      console.log(`ok   ${locale} ← ${item.source}`);
    } else {
      failed++;
      console.error(`FAIL ${locale}: snippet drifted from ${item.source}`);
      console.error(`  ${JSON.stringify(snippet.slice(0, 160))}`);
    }
  }
}

if (failed > 0) {
  console.error(`\n${failed} snippet(s) do not match their sources.`);
  process.exit(1);
}
console.log(`\nall ${checked} snippets match their sources.`);
