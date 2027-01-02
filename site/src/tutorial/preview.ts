import { closePlayground, openPlayground } from "./playground";
import { depthProbe } from "./depth";
import { turntable } from "./turntable";

type Translation = { en: string; zh: string };
type Preview = {
  runtime?: "wasm32";
  dependencies?: string[][];
  featured?: boolean;
  pending?: boolean;
  entry?: string;
  title?: Translation;
  description?: Translation;
  image?: string;
  depth?: string;
  turntable?: number;
  video?: string;
  output?: string;
  expected?: string;
  error?: string;
  blocked?: string;
  framesPerSecond?: number;
  shots?: (Translation & { frame: number })[];
};

const language = document.documentElement.lang.startsWith("zh") ? "zh" : "en";
const data: {libraries: Record<string, string>; previews: Record<string, Preview>} =
  JSON.parse(document.getElementById("previews")!.textContent!);
const previews = new Map(Object.entries(data.previews));
const libraries = data.libraries;
export const featured = Array.from(previews.values()).find(preview => preview.featured)?.entry;

export function previewFor(path: string): Preview {
  const folders = path.slice(0, -3).split("/");
  const settings = folders.map((_, index) => previews.get(folders.slice(0, index + 1).join("/")));
  return Object.assign({}, ...settings);
}

const preview = document.getElementById("preview")!;
const result = document.getElementById("result")!;
const expand = document.querySelector<HTMLAnchorElement>("#expand")!;
const display = document.getElementById("display")!;
const title = document.getElementById("example-title")!;
const caption = document.getElementById("caption")!;
const entry = document.querySelector<HTMLAnchorElement>("#entry")!;
const chapters = document.getElementById("chapters")!;

function showShots(video: HTMLVideoElement, data: Preview) {
  const shots = data.shots!;
  const frequency = data.framesPerSecond!;
  const buttons = shots.map(shot => {
    const seconds = shot.frame / frequency;
    const button = document.createElement("button");
    const time = document.createElement("time");
    time.textContent = seconds.toFixed(2) + "s";
    button.append(time, shot[language]);
    button.addEventListener("click", () => {
      video.currentTime = seconds;
      video.play();
    });
    return button;
  });
  chapters.append(...buttons);
  function selectShot() {
    const frame = Math.round(video.currentTime * frequency);
    const next = shots.findIndex(shot => shot.frame > frame);
    const active = (next === -1 ? shots.length : next) - 1;
    buttons.forEach((button, index) => {
      if (index === active) button.setAttribute("aria-current", "time");
      else button.removeAttribute("aria-current");
    });
  }
  video.addEventListener("timeupdate", selectShot);
  selectShot();
}

export function clearPreview() {
  closePlayground();
  const video = display.querySelector("video");
  if (video) {
    video.pause();
    video.removeAttribute("src");
    video.load();
  }
  chapters.replaceChildren();
  display.replaceChildren();
}

export function showPreview(file: {path: string; source: string; preview: Preview}) {
  const data = file.preview;
  const kind = data.runtime ?? (data.pending ? "pending" : (["video", "image", "output", "expected", "error", "blocked"] as const)
    .find(key => data[key] !== undefined) ?? "library");
  result.textContent = kind === "wasm32" ? (language === "zh" ? "实时预览" : "Live preview") : result.dataset[kind]!;
  preview.dataset.kind = kind;
  title.textContent = data.title?.[language] ?? "";
  caption.textContent = data.description?.[language] ?? (kind === "library" ? caption.dataset.unavailable! : "");
  entry.hidden = !data.entry || data.entry === file.path;
  if (!entry.hidden) entry.href = "#/" + data.entry!.split("/").map(encodeURIComponent).join("/");
  const asset = data.video ?? data.image;
  expand.hidden = !asset || Boolean(data.turntable);
  if (asset) expand.href = asset;
  if (data.video && display.querySelector("video")?.getAttribute("src") === data.video) return;
  clearPreview();
  preview.scrollTop = 0;
  if (kind === "wasm32") {
    openPlayground(file.source, data.dependencies?.map(module => module.map(path => libraries[path])));
  } else if (kind === "video") {
    const video = document.createElement("video");
    video.preload = "none";
    video.controls = true;
    video.playsInline = true;
    if (data.image) video.poster = data.image;
    video.src = data.video!;
    video.setAttribute("aria-label", title.textContent || file.path);
    display.append(video);
    if (data.shots) showShots(video, data);
  } else if (data.turntable) {
    display.append(turntable(data.image!, data.turntable, title.textContent || file.path));
  } else if (kind === "image") {
    const image = document.createElement("img");
    image.src = data.image!;
    image.alt = title.textContent || file.path;
    if (data.depth) {
      const panel = document.createElement("div");
      panel.className = "probe";
      panel.dataset.depth = display.dataset.depth;
      display.append(panel);
      depthProbe(panel, image, data.depth);
    } else display.append(image);
  } else if (kind !== "pending" && kind !== "library") {
    const terminal = document.createElement("pre");
    terminal.textContent = data[kind]!;
    display.append(terminal);
  }
}
