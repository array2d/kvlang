const sources = import.meta.glob<string>("../../../stdlib/**/*.kv", {
  query: "?raw",
  import: "default",
  eager: true,
});

export const files = Object.entries(sources).map(([file, source]) => {
  const path = file.slice("../../../".length);
  return { path, source, url: `https://github.com/array2d/kvlang/blob/master/${path}` };
}).sort((left, right) => left.path.localeCompare(right.path));

export type KvFile = (typeof files)[number];
